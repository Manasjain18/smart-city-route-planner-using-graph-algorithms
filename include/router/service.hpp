// The HTTP API without the HTTP: parameters in, status and JSON out. The server
// program only moves bytes, so everything here is testable without sockets.

#pragma once

#include <array>
#include <condition_variable>
#include <cstddef>
#include <cstdint>
#include <map>
#include <mutex>
#include <optional>
#include <string>
#include <vector>

#include "router/engine.hpp"
#include "router/closures.hpp"
#include "router/road_index.hpp"
#include "router/serialization.hpp"

namespace router {

/// Admission control: `running` searches at once, `waiting` more may queue, and
/// the rest are turned away at once. Those queued are served in order of
/// arrival, and a newcomer cannot take a slot ahead of them.
class SearchSlots {
public:
    SearchSlots(std::size_t running, std::size_t waiting);

    /// A held slot, released on destruction.
    class Lease {
    public:
        Lease(SearchSlots& owner, std::size_t index) noexcept : owner_(&owner), index_(index) {}
        Lease(Lease&& other) noexcept : owner_(other.owner_), index_(other.index_) {
            other.owner_ = nullptr;
        }
        Lease(const Lease&) = delete;
        Lease& operator=(const Lease&) = delete;
        Lease& operator=(Lease&&) = delete;
        ~Lease() {
            if (owner_ != nullptr) owner_->release(index_);
        }
        /// In [0, running): identifies this slot's scratch memory.
        [[nodiscard]] std::size_t index() const noexcept { return index_; }

    private:
        SearchSlots* owner_;
        std::size_t index_;
    };

    /// Blocks while queued. nullopt if the queue is already full.
    [[nodiscard]] std::optional<Lease> acquire();

    [[nodiscard]] std::size_t waiting() const;

private:
    void release(std::size_t index) noexcept;

    mutable std::mutex mutex_;
    std::condition_variable freed_;
    std::vector<std::size_t> free_;
    std::size_t waiting_ = 0;
    std::size_t max_waiting_;
    std::uint64_t next_ticket_ = 0;  ///< given to the next request that must wait
    std::uint64_t now_serving_ = 0;  ///< the waiter whose turn is next
};

struct Reply {
    int status = 200;
    std::string body;  ///< JSON
};

class Service {
public:
    static constexpr std::size_t kRunning = 2;
    static constexpr std::size_t kWaiting = 4;
    static constexpr double kSnapLimitM = 5000;
    static constexpr double kSnapWarningM = 1000;
    static constexpr std::size_t kMaxPlaces = 10;
    static constexpr std::size_t kMaxQueryBytes = 100;
    static constexpr double kClosurePointLimitM = 100;  ///< for "at" in a closure change
    static constexpr std::size_t kMaxChangesPerRequest = 100;
    static constexpr std::size_t kMaxAffectedRoads = 10'000;

    /// Takes a loaded graph file. Without an admin token, closures cannot be
    /// changed over the API. Throws GraphError without roads to route on.
    explicit Service(GraphFile file, std::string admin_token = {});

    /// GET /v1/route. Parameters: from and to as "lat,lon"; optionally metric,
    /// algorithm and geometry. Safe to call from many threads.
    [[nodiscard]] Reply route(const std::multimap<std::string, std::string>& parameters);

    /// GET /v1/places. Parameter q: the start, or any part, of a city or town
    /// name, ignoring ASCII case. At most kMaxPlaces results, cities first.
    [[nodiscard]] Reply places(const std::multimap<std::string, std::string>& parameters) const;

    /// GET /v1/closures: every road that is closed or slowed.
    [[nodiscard]] Reply closures() const;

    /// POST /v1/closures. `authorization` is the request's Authorization header,
    /// which must be "Bearer <admin token>". The body is
    ///   {"changes": [{"road": 7, "action": "close"},
    ///                {"at": "lat,lon", "action": "slow", "factor": 2.5},
    ///                {"road": 9, "action": "restore"}]}
    /// All changes take effect together, or none does.
    [[nodiscard]] Reply change_closures(const std::string& authorization, const std::string& body);

    /// Applies the closures of a start-up file: the same body, without a size
    /// limit. If it names roads by ID it must also give the "graph_version" they
    /// belong to. Throws GraphError if anything in it is wrong.
    void load_closures(const std::string& text);

    [[nodiscard]] Reply info() const;
    [[nodiscard]] static Reply health();
    [[nodiscard]] static Reply error(int status, const std::string& message);

private:
    /// The nearest road within `limit_m`. Closed roads are skipped if `closures`
    /// is given. nullopt if there is none.
    [[nodiscard]] std::optional<RoadSnap> snap(Coordinate point, double limit_m,
                                               const ClosureSnapshot* closures) const;
    /// Parses and applies changes; returns how many. Throws on anything wrong.
    std::size_t apply_changes(const std::string& text, std::size_t max_changes,
                              bool require_version);

    GraphMetadata metadata_;
    RoutingEngine engine_;
    RoadIndex index_;
    std::vector<Place> places_;
    bool synthetic_;
    std::string admin_token_;
    std::optional<ClosureStore> closures_;  // optional only to build it late
    std::mutex change_mutex_;               // makes the size check and apply one step
    SearchSlots slots_{kRunning, kWaiting};
    std::array<SearchWorkspace, kRunning> workspaces_;
};

}  // namespace router

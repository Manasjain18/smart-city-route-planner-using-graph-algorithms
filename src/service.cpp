#include "router/service.hpp"

#include <algorithm>
#include <charconv>
#include <cmath>
#include <cstdint>
#include <limits>
#include <nlohmann/json.hpp>
#include <numbers>
#include <set>
#include <string_view>
#include <utility>

#include "router/geo.hpp"

namespace router {

using nlohmann::json;

SearchSlots::SearchSlots(std::size_t running, std::size_t waiting) : max_waiting_(waiting) {
    for (std::size_t i = 0; i < running; ++i) free_.push_back(i);
}

std::optional<SearchSlots::Lease> SearchSlots::acquire() {
    std::unique_lock lock(mutex_);
    // A free slot belongs to whoever is already queued for it.
    if (free_.empty() || waiting_ != 0) {
        if (waiting_ >= max_waiting_) return std::nullopt;
        const std::uint64_t ticket = next_ticket_++;
        ++waiting_;
        freed_.wait(lock, [this, ticket] { return !free_.empty() && ticket == now_serving_; });
        --waiting_;
        ++now_serving_;
        freed_.notify_all();  // the next in line may have a slot too
    }
    const std::size_t index = free_.back();
    free_.pop_back();
    return std::make_optional<Lease>(*this, index);
}

std::size_t SearchSlots::waiting() const {
    const std::scoped_lock lock(mutex_);
    return waiting_;
}

void SearchSlots::release(std::size_t index) noexcept {
    {
        const std::scoped_lock lock(mutex_);
        free_.push_back(index);  // never reallocates: capacity was reached at start
    }
    freed_.notify_all();  // only the waiter whose turn it is will proceed
}

namespace {

struct BadRequest {
    std::string message;
    int status = 400;
};

std::optional<double> parse_double(std::string_view text) {
    double value = 0;
    const char* end = text.data() + text.size();
    const auto [stop, error] = std::from_chars(text.data(), end, value);
    if (error != std::errc{} || stop != end || !std::isfinite(value)) return std::nullopt;
    return value;
}

Coordinate parse_point(const std::string& name, const std::string& text) {
    const std::size_t comma = text.find(',');
    if (comma != std::string::npos) {
        const std::string_view view = text;
        const auto lat = parse_double(view.substr(0, comma));
        const auto lon = parse_double(view.substr(comma + 1));
        if (lat && lon && std::abs(*lat) <= 90 && std::abs(*lon) <= 180) {
            return {static_cast<std::int32_t>(std::llround(*lat * 1e7)),
                    static_cast<std::int32_t>(std::llround(*lon * 1e7))};
        }
    }
    throw BadRequest{name + " must be 'latitude,longitude' in degrees"};
}

json point_json(Coordinate c) { return {c.lat_e7 / 1e7, c.lon_e7 / 1e7}; }

json snap_json(const RoadSnap& snap) {
    return {{"distance_m", std::llround(snap.distance_m)},
            {"road", snap.road},
            {"point", point_json(snap.point)},
            {"warning", snap.distance_m > Service::kSnapWarningM ? json("far_from_road") : json()}};
}

std::string dump(const json& body) {
    return body.dump(-1, ' ', false, json::error_handler_t::replace);
}

/// Parses JSON, refusing an object that names a field twice: the library would
/// otherwise keep the last one without saying so. Text that is not JSON, or not
/// UTF-8, gives a discarded value.
json parse_strict(const std::string& text) {
    std::vector<std::set<std::string>> open_objects;
    bool repeated = false;
    const auto watch = [&](int, json::parse_event_t event, json& parsed) {
        if (event == json::parse_event_t::object_start) {
            open_objects.emplace_back();
        } else if (event == json::parse_event_t::object_end) {
            open_objects.pop_back();
        } else if (event == json::parse_event_t::key) {
            repeated |= !open_objects.back().insert(parsed.get<std::string>()).second;
        }
        return true;
    };
    json value = json::parse(text, watch, false);
    if (repeated) throw BadRequest{"a field is repeated"};
    return value;
}

/// Compares in time that does not depend on where two equal-length strings differ.
bool same_secret(std::string_view a, std::string_view b) {
    if (a.size() != b.size()) return false;
    unsigned difference = 0;
    for (std::size_t i = 0; i < a.size(); ++i) {
        difference |= static_cast<unsigned char>(a[i] ^ b[i]);
    }
    return difference == 0;
}

double rounded(double value, double per_unit) { return std::round(value * per_unit) / per_unit; }

}  // namespace

Service::Service(GraphFile file, std::string admin_token)
    : metadata_(std::move(file.metadata)),
      engine_(std::move(file.graph), std::move(file.roads)),
      index_(file.index),
      places_(std::move(file.places)),
      synthetic_(metadata_.description.starts_with("SYNTHETIC")),
      admin_token_(std::move(admin_token)) {
    if (engine_.graph().node_count() == 0 || engine_.roads().road_count() == 0) {
        throw GraphError("serving needs a non-empty graph with coordinates and roads");
    }
    if (index_.empty()) index_ = RoadIndex::build(engine_.graph(), engine_.roads());
    closures_.emplace(engine_.roads().road_count());
    for (const LandmarkTable& table : file.landmarks) engine_.set_landmarks(table);
    // Cities before towns, then by name, so that searching keeps a useful order.
    std::stable_sort(places_.begin(), places_.end(), [](const Place& a, const Place& b) {
        return a.kind != b.kind ? a.kind < b.kind : a.name < b.name;
    });
    // Allocate the scratch memory now, so it cannot fail or surprise later.
    for (SearchWorkspace& ws : workspaces_) {
        static_cast<void>(engine_.route(0, 0, Metric::time, Algorithm::dijkstra, ws));
    }
}

std::optional<RoadSnap> Service::snap(Coordinate point, double limit_m,
                                      const ClosureSnapshot* closures) const {
    const RoadIndex::Accept open = [](const void* context, RoadId road) {
        return !static_cast<const ClosureSnapshot*>(context)->is_closed(road);
    };
    auto found = index_.nearest(engine_.graph(), engine_.roads(), point, limit_m,
                                closures != nullptr ? open : nullptr, closures);
    // The index measures on a flat map; hold the great-circle distance to the limit.
    if (found && found->distance_m > limit_m) return std::nullopt;
    return found;
}

std::size_t Service::apply_changes(const std::string& text, std::size_t max_changes,
                                   bool require_version) {
    const json body = parse_strict(text);
    if (!body.is_object() || !body.contains("changes") || !body["changes"].is_array()) {
        throw BadRequest{"the body must be a JSON object with a 'changes' array"};
    }
    for (const auto& [name, value] : body.items()) {
        if (name != "changes" && name != "graph_version") {
            throw BadRequest{"unknown field: " + name};
        }
    }
    const bool versioned = body.contains("graph_version");
    if (versioned && body["graph_version"] != json(metadata_.build_id)) {
        throw BadRequest{"these road IDs belong to another graph version", 409};
    }
    const json& entries = body["changes"];
    if (entries.empty() || entries.size() > max_changes) {
        throw BadRequest{"give 1 to " + std::to_string(max_changes) + " changes"};
    }

    std::vector<RoadChange> changes;
    for (const json& entry : entries) {
        if (!entry.is_object()) throw BadRequest{"each change must be an object"};
        for (const auto& [name, value] : entry.items()) {
            if (name != "road" && name != "at" && name != "action" && name != "factor") {
                throw BadRequest{"unknown field: " + name};
            }
        }
        if (entry.contains("road") == entry.contains("at")) {
            throw BadRequest{"each change needs exactly one of 'road' and 'at'"};
        }
        RoadChange change;
        if (entry.contains("road")) {
            if (require_version && !versioned) {
                throw BadRequest{"changes by road ID need 'graph_version'"};
            }
            const json& road = entry["road"];
            if (!road.is_number_unsigned() ||
                road.get<std::uint64_t>() >= engine_.roads().road_count()) {
                throw BadRequest{"'road' is not a road ID of this graph"};
            }
            change.road = static_cast<RoadId>(road.get<std::uint64_t>());
        } else {
            if (!entry["at"].is_string()) throw BadRequest{"'at' must be 'latitude,longitude'"};
            const Coordinate at = parse_point("at", entry["at"].get<std::string>());
            const auto found = snap(at, kClosurePointLimitM, nullptr);
            if (!found) throw BadRequest{"no road within 100 m of 'at'", 422};
            change.road = found->road;
        }

        const std::string action = entry.contains("action") && entry["action"].is_string()
                                       ? entry["action"].get<std::string>()
                                       : "";
        if (action != "close" && action != "slow" && action != "restore") {
            throw BadRequest{"'action' must be close, slow or restore"};
        }
        if (entry.contains("factor") != (action == "slow")) {
            throw BadRequest{"'factor' goes with 'slow', and only with it"};
        }
        if (action == "close") {
            change.factor = kClosed;
        } else if (action == "slow") {
            const json& factor = entry["factor"];
            const double value = factor.is_number() ? factor.get<double>() : 0;
            if (!(value >= 1 && value <= kSlowest / kNormal)) {
                throw BadRequest{"'factor' must be a number from 1 to 100"};
            }
            change.factor = static_cast<RoadFactor>(std::ceil(value * kNormal - 1e-6));
        }
        changes.push_back(change);
    }

    const std::scoped_lock lock(change_mutex_);
    // An upper bound on the result's size is enough to keep it bounded.
    const bool growing = std::any_of(changes.begin(), changes.end(), [](const RoadChange& c) {
        return c.factor != kNormal;
    });
    if (growing && closures_->current()->affected().size() + changes.size() > kMaxAffectedRoads) {
        throw BadRequest{"too many roads are closed or slowed already", 409};
    }
    closures_->apply(changes);
    return changes.size();
}

Reply Service::change_closures(const std::string& authorization, const std::string& body) {
    if (admin_token_.empty()) return error(403, "changing closures is disabled on this server");
    constexpr std::string_view kScheme = "Bearer ";
    if (!authorization.starts_with(kScheme) ||
        !same_secret(std::string_view(authorization).substr(kScheme.size()), admin_token_)) {
        return error(401, "a valid admin token is required");
    }
    try {
        const std::size_t applied = apply_changes(body, kMaxChangesPerRequest, false);
        return {200, dump({{"applied", applied},
                           {"closures_in_force", closures_->current()->affected().size()}})};
    } catch (const BadRequest& bad) {
        return error(bad.status, bad.message);
    }
}

void Service::load_closures(const std::string& text) {
    try {
        static_cast<void>(apply_changes(text, kMaxAffectedRoads, true));
    } catch (const BadRequest& bad) {
        throw GraphError("closures file: " + bad.message);
    }
}

Reply Service::closures() const {
    const auto snapshot = closures_->current();
    json roads = json::array();
    for (const RoadId r : snapshot->affected()) {
        const Road& road = engine_.roads().road(r);
        const RoadFactor factor = snapshot->factor(r);
        json item{{"road", r},
                  {"action", factor == kClosed ? "close" : "slow"},
                  {"from", point_json(engine_.graph().coordinates()[road.from])},
                  {"to", point_json(engine_.graph().coordinates()[road.to])}};
        if (factor != kClosed) item["factor"] = static_cast<double>(factor) / kNormal;
        roads.push_back(std::move(item));
    }
    return {200, dump({{"graph_version", metadata_.build_id}, {"closures", roads}})};
}

namespace {

std::string ascii_lower(std::string text) {
    for (char& c : text) {
        if (c >= 'A' && c <= 'Z') c = static_cast<char>(c - 'A' + 'a');
    }
    return text;
}

}  // namespace

Reply Service::places(const std::multimap<std::string, std::string>& parameters) const {
    const auto found = parameters.find("q");
    if (parameters.size() != 1 || found == parameters.end() || found->second.empty() ||
        found->second.size() > kMaxQueryBytes) {
        return error(400, "give one parameter, q, of 1 to 100 bytes");
    }
    const std::string wanted = ascii_lower(found->second);
    // Names starting with the query come before names merely containing it. A
    // linear scan: there are only a few thousand cities and towns.
    std::vector<const Place*> starts;
    std::vector<const Place*> contains;
    for (const Place& place : places_) {
        const std::size_t at = ascii_lower(place.name).find(wanted);
        if (at == 0) {
            starts.push_back(&place);
        } else if (at != std::string::npos) {
            contains.push_back(&place);
        }
    }
    starts.insert(starts.end(), contains.begin(), contains.end());
    if (starts.size() > kMaxPlaces) starts.resize(kMaxPlaces);

    json results = json::array();
    for (const Place* place : starts) {
        results.push_back({{"name", place->name},
                           {"kind", place->kind == PlaceKind::city ? "city" : "town"},
                           {"latitude", place->at.lat_e7 / 1e7},
                           {"longitude", place->at.lon_e7 / 1e7}});
    }
    return {200, json{{"places", results}}.dump(-1, ' ', false, json::error_handler_t::replace)};
}

Reply Service::error(int status, const std::string& message) {
    return {status, json{{"error", message}}.dump(-1, ' ', false, json::error_handler_t::replace)};
}

Reply Service::health() { return {200, R"({"status":"ok"})"}; }

Reply Service::info() const {
    json landmarks = json::object();
    for (const Metric metric : {Metric::time, Metric::distance}) {
        if (const LandmarkTable* table = engine_.landmarks(metric)) {
            landmarks[std::string(to_string(metric))] = table->count();
        }
    }
    const json body{{"graph_version", metadata_.build_id},
                    {"source_date", metadata_.source_date},
                    {"description", metadata_.description},
                    {"synthetic", synthetic_},
                    {"nodes", engine_.graph().node_count()},
                    {"arcs", engine_.graph().arc_count()},
                    {"landmarks", landmarks},
                    {"places", places_.size()},
                    {"roads", engine_.roads().road_count()},
                    {"shape_points", engine_.roads().points().size()},
                    {"closures_in_force", closures_->current()->affected().size()},
                    {"closures_editable", !admin_token_.empty()},
                    {"snap_limit_m", kSnapLimitM}};
    return {200, body.dump(-1, ' ', false, json::error_handler_t::replace)};
}

Reply Service::route(const std::multimap<std::string, std::string>& parameters) {
    Coordinate from;
    Coordinate to;
    Metric metric = Metric::time;
    std::optional<Algorithm> requested;
    bool geometry = false;
    try {
        for (const auto& [name, value] : parameters) {
            if (parameters.count(name) != 1) throw BadRequest{"a parameter is repeated"};
            if (name == "from" || name == "to") continue;
            if (name == "metric" && (value == "time" || value == "distance")) {
                metric = value == "time" ? Metric::time : Metric::distance;
            } else if (name == "algorithm" && value == "dijkstra") {
                requested = Algorithm::dijkstra;
            } else if (name == "algorithm" && value == "astar") {
                requested = Algorithm::astar;
            } else if (name == "algorithm" && value == "alt") {
                requested = Algorithm::alt;
            } else if (name == "geometry" && (value == "true" || value == "false")) {
                geometry = value == "true";
            } else {
                throw BadRequest{"unknown parameter or value: " + name};
            }
        }
        const auto required = [&parameters](const char* name) {
            const auto found = parameters.find(name);
            if (found == parameters.end()) throw BadRequest{std::string("missing ") + name};
            return parse_point(name, found->second);
        };
        from = required("from");
        to = required("to");
    } catch (const BadRequest& bad) {
        return error(400, bad.message);
    }

    const bool has_landmarks = engine_.landmarks(metric) != nullptr;
    if (requested == Algorithm::alt && !has_landmarks) {
        return error(400, "this graph has no landmarks for that metric");
    }
    const Algorithm algorithm =
        requested.value_or(has_landmarks ? Algorithm::alt : Algorithm::astar);

    // Only work from here on costs real CPU, so only this is rationed.
    const auto lease = slots_.acquire();
    if (!lease) return error(503, "busy; retry later");

    // One snapshot for the whole query, so it never sees half of an update.
    const auto snapshot = closures_->current();
    const ClosureSnapshot* in_force = snapshot->affected().empty() ? nullptr : snapshot.get();
    const auto start = snap(from, kSnapLimitM, in_force);
    const auto goal = snap(to, kSnapLimitM, in_force);
    if (!start || !goal) return error(422, "no open road within the snapping limit");
    const Trip trip = engine_.between({start->road, start->fraction}, {goal->road, goal->fraction},
                                      metric, algorithm, workspaces_[lease->index()], in_force);
    if (!trip.found()) return error(404, "no route between these points");

    json limitations{"turn_restrictions_not_applied", "free_flow_speeds_assumed",
                     "no_live_traffic"};
    if (synthetic_) limitations.push_back("synthetic_data");

    json body{{"graph_version", metadata_.build_id},
              {"metric", to_string(metric)},
              {"algorithm", to_string(algorithm)},
              {"estimated_minutes", rounded(static_cast<double>(trip.time_ms) / 60'000, 10)},
              {"distance_km", rounded(static_cast<double>(trip.length_dm) / 10'000, 1000)},
              {"from_snap", snap_json(*start)},
              {"to_snap", snap_json(*goal)},
              {"closures_in_force", snapshot->affected().size()},
              {"settled_nodes", trip.stats.settled},
              {"limitations", limitations}};
    if (geometry) {
        json points = json::array();
        for (const Coordinate c : engine_.line(trip)) points.push_back(point_json(c));
        body["geometry"] = std::move(points);
    }
    return {200, dump(body)};
}

}  // namespace router

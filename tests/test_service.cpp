#include <gtest/gtest.h>

#include <atomic>
#include <chrono>
#include <map>
#include <mutex>
#include <nlohmann/json.hpp>
#include <sstream>
#include <string>
#include <thread>
#include <vector>

#include "router/road_network.hpp"
#include "router/service.hpp"
#include "router/text_import.hpp"

namespace router {
namespace {

using nlohmann::json;
using Parameters = std::multimap<std::string, std::string>;

// 0 -> 1 -> 2 along a parallel of latitude, about 1 km per step, and node 3
// with an arc only towards node 0.
GraphFile town() {
    std::istringstream text(
        "nodes 4\n"
        "coord 0 28.60 77.200\ncoord 1 28.60 77.210\ncoord 2 28.60 77.220\n"
        "coord 3 28.70 77.200\n"
        "road 0 1 60000 10000\nroad 1 2 60000 10000\narc 3 0 600000 111000\n");
    GraphFile file;
    const Network network = network_from_graph(read_text_graph(text));
    file.graph = network.graph;
    file.roads = network.roads;
    file.metadata = {"2026-01-01", "town-1", "hand made"};
    return file;
}

json route(Service& service, const Parameters& p, int status) {
    const Reply reply = service.route(p);
    EXPECT_EQ(reply.status, status) << reply.body;
    return json::parse(reply.body);
}

TEST(Service, AnswersARouteWithSnapDistancesAndLimitations) {
    Service service(town());
    const json r = route(service, {{"from", "28.5999,77.2"}, {"to", "28.6,77.22"}}, 200);
    EXPECT_EQ(r["graph_version"], "town-1");
    EXPECT_EQ(r["metric"], "time");
    EXPECT_EQ(r["algorithm"], "astar");  // no landmarks in this file
    EXPECT_DOUBLE_EQ(r["estimated_minutes"].get<double>(), 2.0);
    EXPECT_DOUBLE_EQ(r["distance_km"].get<double>(), 2.0);
    EXPECT_EQ(r["from_snap"]["distance_m"], 11);
    EXPECT_TRUE(r["from_snap"]["warning"].is_null());
    EXPECT_FALSE(r.contains("geometry"));
    EXPECT_EQ(r["limitations"].size(), 3U);

    const json g = route(
        service,
        {{"from", "28.6,77.2"}, {"to", "28.6,77.22"}, {"geometry", "true"},
         {"algorithm", "dijkstra"}, {"metric", "distance"}},
        200);
    ASSERT_EQ(g["geometry"].size(), 3U);
    EXPECT_DOUBLE_EQ(g["geometry"][1][1].get<double>(), 77.21);
}

TEST(Service, WarnsThenRejectsPointsFarFromAnyRoad) {
    Service service(town());
    const json warned =
        route(service, {{"from", "28.58,77.21"}, {"to", "28.6,77.22"}}, 200);
    EXPECT_EQ(warned["from_snap"]["warning"], "far_from_road");
    route(service, {{"from", "28.50,77.21"}, {"to", "28.6,77.22"}}, 422);
    route(service, {{"from", "28.6,77.21"}, {"to", "0,0"}}, 422);
}

TEST(Service, ReportsNoRoute) {
    Service service(town());
    route(service, {{"from", "28.6,77.2"}, {"to", "28.7,77.2"}}, 404);
}

TEST(Service, RejectsBadParameters) {
    Service service(town());
    const Parameters good{{"from", "28.6,77.2"}, {"to", "28.6,77.22"}};
    const std::vector<std::pair<std::string, std::string>> extra{
        {"metric", "cheapest"}, {"algorithm", "bfs"}, {"algorithm", "alt"},
        {"geometry", "yes"},    {"bogus", "1"},       {"from", "28.6,77.2"},
    };
    for (const auto& pair : extra) {
        Parameters p = good;
        p.insert(pair);
        route(service, p, 400);
    }
    for (const char* point : {"", "28.6", "28.6,", "a,b", "91,0", "0,181", "nan,0", "inf,0",
                              "28.6,77.2,1", " 28.6,77.2"}) {
        route(service, {{"from", point}, {"to", "28.6,77.22"}}, 400);
    }
    route(service, {{"from", "28.6,77.2"}}, 400);
}

TEST(Service, UsesAltWhenLandmarksExist) {
    GraphFile file = town();
    const std::vector<NodeId> at{2};
    file.landmarks.push_back(build_landmarks(file.graph, Metric::time, at));
    Service service(std::move(file));
    EXPECT_EQ(route(service, {{"from", "28.6,77.2"}, {"to", "28.6,77.22"}}, 200)["algorithm"],
              "alt");
    EXPECT_EQ(json::parse(service.info().body)["landmarks"]["time"], 1);
}

TEST(Service, FindsPlacesByName) {
    GraphFile file = town();
    file.places = {{"Rampur Town", {286'000'000, 772'000'000}, PlaceKind::town},
                   {"Old Rampur", {286'000'000, 772'100'000}, PlaceKind::city},
                   {"Rampur", {286'000'000, 772'200'000}, PlaceKind::city},
                   {"Sitapur", {287'000'000, 772'000'000}, PlaceKind::city}};
    const Service service(std::move(file));
    const Reply reply = service.places({{"q", "RAMP"}});
    ASSERT_EQ(reply.status, 200);
    const json found = json::parse(reply.body)["places"];
    ASSERT_EQ(found.size(), 3U);
    EXPECT_EQ(found[0]["name"], "Rampur");  // starts with, city
    EXPECT_EQ(found[1]["name"], "Rampur Town");  // starts with, town
    EXPECT_EQ(found[2]["name"], "Old Rampur");  // only contains
    EXPECT_DOUBLE_EQ(found[0]["longitude"].get<double>(), 77.22);
    EXPECT_TRUE(json::parse(service.places({{"q", "zzz"}}).body)["places"].empty());
    EXPECT_EQ(service.places({}).status, 400);
    EXPECT_EQ(service.places({{"q", ""}}).status, 400);
    EXPECT_EQ(service.places({{"q", std::string(101, 'a')}}).status, 400);
    EXPECT_EQ(service.places({{"q", "a"}, {"limit", "5"}}).status, 400);
    EXPECT_EQ(json::parse(service.info().body)["places"], 4);
}

TEST(Service, RefusesGraphsItCannotServe) {
    EXPECT_THROW(Service{GraphFile{}}, GraphError);
    GraphFile file;
    file.graph = Graph::from_arcs(2, {});  // no roads to snap to
    EXPECT_THROW(Service{std::move(file)}, GraphError);
}

TEST(Service, RoutesFromPartwayAlongARoad) {
    Service service(town());
    const json r = route(
        service, {{"from", "28.6,77.205"}, {"to", "28.6,77.215"}, {"geometry", "true"}}, 200);
    EXPECT_DOUBLE_EQ(r["distance_km"].get<double>(), 1.0);
    EXPECT_EQ(r["from_snap"]["distance_m"], 0);
    ASSERT_EQ(r["geometry"].size(), 3U);
    EXPECT_NEAR(r["geometry"][0][1].get<double>(), 77.205, 1e-6);
    EXPECT_NEAR(r["geometry"][2][1].get<double>(), 77.215, 1e-6);
}

TEST(Service, ClosuresNeedTheAdminToken) {
    Service locked(town());
    const std::string close = R"({"changes":[{"road":0,"action":"close"}]})";
    EXPECT_EQ(locked.change_closures("Bearer secret", close).status, 403);
    Service service(town(), "secret");
    for (const char* header : {"", "secret", "Bearer ", "Bearer secreT", "Bearer secret "}) {
        EXPECT_EQ(service.change_closures(header, close).status, 401) << header;
    }
    EXPECT_TRUE(json::parse(service.closures().body)["closures"].empty());
}

TEST(Service, ClosuresChangeRoutesAndCanBeLifted) {
    Service service(town(), "secret");
    const Parameters across{{"from", "28.6,77.201"}, {"to", "28.6,77.219"}};
    const double before = route(service, across, 200)["estimated_minutes"].get<double>();
    const auto change = [&service](const std::string& body, int status) {
        const Reply reply = service.change_closures("Bearer secret", body);
        EXPECT_EQ(reply.status, status) << body << " -> " << reply.body;
        return reply;
    };

    change(R"({"changes":[{"at":"28.6,77.215","action":"slow","factor":3}]})", 200);
    EXPECT_GT(route(service, across, 200)["estimated_minutes"].get<double>(), before);
    const json listed = json::parse(service.closures().body)["closures"];
    ASSERT_EQ(listed.size(), 1U);
    EXPECT_EQ(listed[0]["action"], "slow");
    EXPECT_DOUBLE_EQ(listed[0]["factor"].get<double>(), 3.0);

    // With the second road closed, its far end snaps to the open road instead.
    change(R"({"changes":[{"at":"28.6,77.215","action":"close"}]})", 200);
    const json moved = route(service, across, 200);
    EXPECT_GT(moved["to_snap"]["distance_m"].get<int>(), 500);
    EXPECT_EQ(moved["closures_in_force"], 1);

    change(R"({"changes":[{"at":"28.6,77.215","action":"restore"}]})", 200);
    EXPECT_DOUBLE_EQ(route(service, across, 200)["estimated_minutes"].get<double>(), before);
}

TEST(Service, RejectsBadClosureChangesWholly) {
    Service service(town(), "secret");
    const std::vector<std::pair<std::string, int>> bad{
        {"", 400},
        {"{", 400},
        {"[]", 400},
        {R"({"changes":[]})", 400},
        {R"({"changes":[1]})", 400},
        {R"({"changes":[{"road":0}]})", 400},
        {R"({"changes":[{"road":99,"action":"close"}]})", 400},
        {R"({"changes":[{"road":-1,"action":"close"}]})", 400},
        {R"({"changes":[{"road":0,"at":"28.6,77.2","action":"close"}]})", 400},
        {R"({"changes":[{"action":"close"}]})", 400},
        {R"({"changes":[{"road":0,"action":"open"}]})", 400},
        {R"({"changes":[{"road":0,"action":"slow"}]})", 400},
        {R"({"changes":[{"road":0,"action":"slow","factor":0.5}]})", 400},
        {R"({"changes":[{"road":0,"action":"slow","factor":101}]})", 400},
        {R"({"changes":[{"road":0,"action":"slow","factor":"2"}]})", 400},
        {R"({"changes":[{"road":0,"action":"close","factor":2}]})", 400},
        {R"({"changes":[{"road":0,"action":"close"},{"road":99,"action":"close"}]})", 400},
        {R"({"changes":[{"at":"10,10","action":"close"}]})", 422},
        {R"({"graph_version":"other","changes":[{"road":0,"action":"close"}]})", 409},
        {R"({"extra":1,"changes":[{"road":0,"action":"close"}]})", 400},
        {R"({"changes":[{"road":0,"action":"close","action":"restore"}]})", 400},
        {R"({"changes":[{"road":1,"road":0,"action":"close"}]})", 400},
        {R"({"changes":[],"changes":[{"road":0,"action":"close"}]})", 400},
        {"{\"changes\":[{\"road\":0,\"action\":\"\xff\xfe\"}]}", 400},
        {R"({"changes":[{"road":0,"action":"slow","factor":1e999}]})", 400},
        {R"({"changes":[{"road":1.5,"action":"close"}]})", 400},
        {std::string(100'000, '['), 400},
    };
    for (const auto& [body, status] : bad) {
        EXPECT_EQ(service.change_closures("Bearer secret", body).status, status) << body;
    }
    EXPECT_TRUE(json::parse(service.closures().body)["closures"].empty());
}

TEST(Service, LoadsAClosuresFileForItsOwnGraphOnly) {
    Service service(town());
    service.load_closures(
        R"({"graph_version":"town-1","changes":[{"road":1,"action":"close"}]})");
    EXPECT_EQ(json::parse(service.closures().body)["closures"].size(), 1U);
    EXPECT_THROW(service.load_closures(R"({"changes":[{"road":1,"action":"close"}]})"),
                 GraphError);
    EXPECT_THROW(service.load_closures(
                     R"({"graph_version":"x","changes":[{"road":1,"action":"close"}]})"),
                 GraphError);
}

TEST(Service, QueriesStayConsistentWhileClosuresChange) {
    Service service(town(), "secret");
    std::atomic<bool> done{false};
    std::atomic<int> wrong{0};
    std::thread writer([&] {
        for (int i = 0; i < 300; ++i) {
            const char* action = i % 2 == 0 ? R"("slow","factor":2)" : R"("restore")";
            const std::string body = std::string(R"({"changes":[{"road":0,"action":)") + action +
                                     R"(},{"road":1,"action":)" + action + "}]}";
            if (service.change_closures("Bearer secret", body).status != 200) ++wrong;
        }
        done = true;
    });
    std::vector<std::thread> readers;
    for (int i = 0; i < 4; ++i) {
        readers.emplace_back([&] {
            do {
                const Reply r = service.route({{"from", "28.6,77.2"}, {"to", "28.6,77.22"}});
                if (r.status == 503) continue;
                // Both roads change together: 2 minutes or 4, never 3.
                const auto minutes = json::parse(r.body)["estimated_minutes"].get<double>();
                if (minutes != 2.0 && minutes != 4.0) ++wrong;
            } while (!done);
        });
    }
    writer.join();
    for (std::thread& t : readers) t.join();
    EXPECT_EQ(wrong.load(), 0);
}

TEST(SearchSlots, TwoRunFourWaitAndTheRestAreRefused) {
    SearchSlots slots(2, 4);
    auto first = slots.acquire();
    auto second = slots.acquire();
    ASSERT_TRUE(first && second);
    EXPECT_NE(first->index(), second->index());

    std::atomic<int> served{0};
    std::vector<std::thread> waiters;
    for (int i = 0; i < 4; ++i) {
        waiters.emplace_back([&slots, &served] {
            if (slots.acquire()) ++served;
        });
    }
    while (slots.waiting() < 4) std::this_thread::sleep_for(std::chrono::milliseconds(1));
    EXPECT_FALSE(slots.acquire());  // the queue is full
    EXPECT_EQ(served.load(), 0);

    first.reset();
    second.reset();
    for (std::thread& t : waiters) t.join();
    EXPECT_EQ(served.load(), 4);
    EXPECT_TRUE(slots.acquire());
}

TEST(SearchSlots, AFreedSlotGoesToTheRequestAlreadyWaiting) {
    for (int round = 0; round < 200; ++round) {
        SearchSlots slots(1, 2);
        auto held = slots.acquire();
        std::mutex mutex;
        std::string order;
        std::thread waiter([&] {
            const auto lease = slots.acquire();
            const std::scoped_lock lock(mutex);
            order += 'w';
        });
        while (slots.waiting() < 1) std::this_thread::yield();

        held.reset();
        {
            // Arrives after the slot is freed, probably before the waiter wakes.
            const auto late = slots.acquire();
            const std::scoped_lock lock(mutex);
            order += 'l';
        }
        waiter.join();
        ASSERT_EQ(order, "wl") << "round " << round;
    }
}

TEST(Service, ConcurrentRequestsGetCorrectOrBusyReplies) {
    Service service(town());
    std::atomic<int> wrong{0};
    std::vector<std::thread> threads;
    for (int i = 0; i < 12; ++i) {
        threads.emplace_back([&service, &wrong] {
            for (int q = 0; q < 50; ++q) {
                const Reply r = service.route({{"from", "28.6,77.2"}, {"to", "28.6,77.22"}});
                if (r.status == 503) continue;
                if (r.status != 200 || json::parse(r.body)["estimated_minutes"] != 2.0) ++wrong;
            }
        });
    }
    for (std::thread& t : threads) t.join();
    EXPECT_EQ(wrong.load(), 0);
}

}  // namespace
}  // namespace router

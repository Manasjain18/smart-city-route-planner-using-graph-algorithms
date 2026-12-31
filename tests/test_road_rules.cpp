#include <gtest/gtest.h>

#include <map>
#include <string>

#include "router/road_rules.hpp"

namespace router {
namespace {

std::optional<WayRule> classify(const std::map<std::string, std::string>& tags) {
    return classify_way([&tags](const char* key) -> std::optional<std::string_view> {
        const auto found = tags.find(key);
        if (found == tags.end()) return std::nullopt;
        return found->second;
    });
}

TEST(RoadRules, KeepsOnlyTheTenClasses) {
    for (const char* kept : {"motorway", "trunk", "primary", "secondary", "tertiary"}) {
        EXPECT_TRUE(classify({{"highway", kept}})) << kept;
        EXPECT_TRUE(classify({{"highway", std::string(kept) + "_link"}})) << kept;
    }
    for (const char* dropped : {"residential", "unclassified", "service", "footway", ""}) {
        EXPECT_FALSE(classify({{"highway", dropped}})) << dropped;
    }
    EXPECT_FALSE(classify({{"waterway", "river"}}));
    EXPECT_FALSE(classify({{"highway", "primary"}, {"area", "yes"}}));
}

TEST(RoadRules, TheMostSpecificAccessTagDecides) {
    EXPECT_FALSE(classify({{"highway", "primary"}, {"access", "no"}}));
    EXPECT_FALSE(classify({{"highway", "primary"}, {"motor_vehicle", "private"}}));
    EXPECT_TRUE(classify({{"highway", "primary"}, {"access", "destination"}}));
    EXPECT_TRUE(classify({{"highway", "primary"}, {"access", "no"}, {"motorcar", "yes"}}));
    EXPECT_FALSE(classify({{"highway", "primary"}, {"access", "yes"}, {"vehicle", "no"}}));
}

TEST(RoadRules, Direction) {
    const auto direction = [](std::map<std::string, std::string> tags) {
        tags.try_emplace("highway", "primary");
        return classify(tags)->direction;
    };
    EXPECT_EQ(direction({}), Direction::both);
    EXPECT_EQ(direction({{"oneway", "yes"}}), Direction::forward);
    EXPECT_EQ(direction({{"oneway", "-1"}}), Direction::backward);
    EXPECT_EQ(direction({{"junction", "roundabout"}}), Direction::forward);
    EXPECT_EQ(direction({{"junction", "roundabout"}, {"oneway", "no"}}), Direction::both);
    EXPECT_EQ(direction({{"highway", "motorway"}}), Direction::forward);
    EXPECT_EQ(direction({{"highway", "motorway_link"}}), Direction::both);
    EXPECT_EQ(direction({{"oneway", "alternating"}}), Direction::both);
}

TEST(RoadRules, WeightsRoundUp) {
    EXPECT_EQ(length_dm(0), 0U);
    EXPECT_EQ(length_dm(0.001), 1U);
    EXPECT_EQ(time_ms(0.001, RoadClass::motorway), 1U);
    EXPECT_EQ(time_ms(1000, RoadClass::motorway), 45'000U);  // 1 km at 80 km/h
    EXPECT_GT(time_ms(1000, RoadClass::tertiary), time_ms(1000, RoadClass::primary));
}

}  // namespace
}  // namespace router

#include "matchmaker/lobby_registry.hpp"

#include <gtest/gtest.h>

#include <set>

namespace p2p::matchmaker {
namespace {

using namespace std::chrono_literals;
using platform::Address;
using platform::TimePoint;

Lobby make(std::string name, std::uint16_t host_port, TimePoint at = TimePoint{}) {
    return Lobby{.name = std::move(name),
                 .host_public = Address::from_octets(1, 2, 3, 4, host_port),
                 .max_players = 4,
                 .last_heartbeat = at};
}

TEST(LobbyRegistry, AddAssignsUniqueNonZeroIds) {
    LobbyRegistry r{1};
    std::set<std::uint32_t> ids;
    for (std::uint16_t i = 0; i < 500; ++i) {
        const auto& lobby = r.add(make("l" + std::to_string(i), i));
        EXPECT_NE(lobby.id, 0U);
        ids.insert(lobby.id);
    }
    EXPECT_EQ(ids.size(), 500U);
    EXPECT_EQ(r.size(), 500U);
}

TEST(LobbyRegistry, FindByIdAndHost) {
    LobbyRegistry r{1};
    const auto id = r.add(make("alpha", 1000)).id;
    ASSERT_NE(r.find(id), nullptr);
    EXPECT_EQ(r.find(id)->name, "alpha");
    ASSERT_NE(r.find_by_host(Address::from_octets(1, 2, 3, 4, 1000)), nullptr);
    EXPECT_EQ(r.find_by_host(Address::from_octets(1, 2, 3, 4, 1001)), nullptr);
    EXPECT_EQ(r.find(id + 1), nullptr);

    EXPECT_TRUE(r.remove(id));
    EXPECT_FALSE(r.remove(id));
    EXPECT_EQ(r.find(id), nullptr);
}

TEST(LobbyRegistry, ListSearchesCaseInsensitivelyAndSortsByName) {
    LobbyRegistry r{1};
    r.add(make("Zeta Squad", 1));
    r.add(make("alpha", 2));
    r.add(make("Friday SQUAD", 3));

    const auto all = r.list("", 0, 16);
    ASSERT_EQ(all.lobbies.size(), 3U);
    EXPECT_EQ(all.lobbies[0]->name, "Friday SQUAD");
    EXPECT_EQ(all.lobbies[1]->name, "Zeta Squad");
    EXPECT_EQ(all.lobbies[2]->name, "alpha");  // byte order: uppercase first

    const auto squads = r.list("squad", 0, 16);
    ASSERT_EQ(squads.lobbies.size(), 2U);
    EXPECT_TRUE(r.list("nope", 0, 16).lobbies.empty());
}

TEST(LobbyRegistry, Paginates) {
    LobbyRegistry r{1};
    for (std::uint16_t i = 0; i < 10; ++i) {
        r.add(make("lobby" + std::to_string(i), i));
    }
    const auto p0 = r.list("", 0, 4);
    const auto p2 = r.list("", 2, 4);
    const auto p9 = r.list("", 9, 4);
    EXPECT_EQ(p0.page_count, 3);
    EXPECT_EQ(p0.lobbies.size(), 4U);
    EXPECT_EQ(p2.lobbies.size(), 2U);
    EXPECT_TRUE(p9.lobbies.empty());
    EXPECT_EQ(p9.page_count, 3);
}

TEST(LobbyRegistry, ExpiresSilentLobbies) {
    LobbyRegistry r{1};
    const auto old_id = r.add(make("old", 1, TimePoint{0s})).id;
    const auto fresh_id = r.add(make("fresh", 2, TimePoint{10s})).id;

    EXPECT_TRUE(r.expire(TimePoint{14s}, 15s).empty());
    const auto removed = r.expire(TimePoint{15s}, 15s);
    ASSERT_EQ(removed.size(), 1U);
    EXPECT_EQ(removed[0].id, old_id);
    EXPECT_NE(r.find(fresh_id), nullptr);
}

}  // namespace
}  // namespace p2p::matchmaker

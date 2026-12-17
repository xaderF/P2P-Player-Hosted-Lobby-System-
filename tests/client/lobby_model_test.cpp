#include "client/lobby_model.hpp"

#include <gtest/gtest.h>

namespace p2p::client {
namespace {

using protocol::LobbyPhase;

LobbyModel lobby_of(std::initializer_list<std::pair<std::uint8_t, const char*>> others,
                    std::uint8_t max = 4) {
    LobbyModel m{1, "alice", max};
    for (const auto& [id, name] : others) {
        EXPECT_TRUE(m.add(id, name));
    }
    return m;
}

TEST(LobbyModel, StartsWithJustTheHost) {
    const LobbyModel m{1, "alice", 3};
    ASSERT_EQ(m.size(), 1U);
    EXPECT_EQ(m.host_id(), 1);
    EXPECT_EQ(m.members()[0].name, "alice");
    EXPECT_EQ(m.phase(), LobbyPhase::Waiting);
    EXPECT_FALSE(m.is_private());
    EXPECT_TRUE(m.all_ready()) << "alone, the host can start";
}

TEST(LobbyModel, MembersStaySortedAndCapped) {
    auto m = lobby_of({{3, "carol"}, {2, "bob"}}, 3);
    EXPECT_EQ(m.members()[1].name, "bob");
    EXPECT_EQ(m.members()[2].name, "carol");
    EXPECT_TRUE(m.full());
    EXPECT_FALSE(m.add(4, "dave")) << "full";
    EXPECT_TRUE(m.remove(2));
    EXPECT_FALSE(m.add(3, "eve")) << "id taken";
    EXPECT_FALSE(m.remove(1)) << "the host can't be removed";
    EXPECT_FALSE(m.remove(9));
}

TEST(LobbyModel, UniqueNamesIgnoreCaseAndFitTheLimit) {
    auto m = lobby_of({{2, "bob"}});
    EXPECT_EQ(m.unique_name("carol"), "carol");
    EXPECT_EQ(m.unique_name("BOB"), "BOB#2");
    EXPECT_EQ(m.unique_name("Alice"), "Alice#2") << "nobody can pose as the host";
    m.add(3, "bob#2");
    EXPECT_EQ(m.unique_name("bob"), "bob#3");

    const std::string long_name(protocol::kMaxPlayerName, 'x');
    m.add(4, long_name);
    const auto renamed = m.unique_name(long_name);
    EXPECT_EQ(renamed, std::string(protocol::kMaxPlayerName - 2, 'x') + "#2");
    EXPECT_LE(renamed.size(), protocol::kMaxPlayerName);
}

TEST(LobbyModel, UniqueNameDoesNotSplitUtf8) {
    // 15 bytes: "zoë" repeated would end mid-character when cut to 14.
    LobbyModel m{1, "ëëëëëëëë", 4};  // 16 bytes, 8 two-byte characters
    const auto renamed = m.unique_name("ëëëëëëëë");
    EXPECT_EQ(renamed, "ëëëëëëë#2");  // 14 bytes + "#2"
}

TEST(LobbyModel, ReadyStartAndReset) {
    auto m = lobby_of({{2, "bob"}, {3, "carol"}});
    EXPECT_FALSE(m.can_start());
    EXPECT_FALSE(m.start());
    EXPECT_TRUE(m.set_ready(2, true));
    EXPECT_FALSE(m.set_ready(2, true)) << "no change";
    EXPECT_FALSE(m.set_ready(1, true)) << "the host doesn't ready up";
    EXPECT_FALSE(m.set_ready(7, true));
    EXPECT_FALSE(m.can_start());
    EXPECT_TRUE(m.set_ready(3, true));
    EXPECT_TRUE(m.can_start());

    EXPECT_TRUE(m.start());
    EXPECT_TRUE(m.playing());
    EXPECT_FALSE(m.start()) << "already playing";
    EXPECT_FALSE(m.set_ready(2, false)) << "no ready changes mid-game";

    EXPECT_TRUE(m.reset());
    EXPECT_EQ(m.phase(), LobbyPhase::Waiting);
    EXPECT_FALSE(m.find(2)->ready) << "everyone readies up again";
    EXPECT_FALSE(m.reset());
}

TEST(LobbyModel, RoundTripsThroughLobbyState) {
    auto m = lobby_of({{2, "bob"}, {4, "dave"}}, 4);
    m.set_ready(4, true);
    m.set_private(true);
    const auto copy = LobbyModel::from_message(m.to_message());
    EXPECT_EQ(copy, m);
    EXPECT_TRUE(copy.is_private());
    EXPECT_TRUE(copy.find(4)->ready);
}

}  // namespace
}  // namespace p2p::client

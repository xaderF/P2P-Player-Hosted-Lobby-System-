// Phase 8: losing the host. The whole path at once, on a bad network: four
// players behind different routers (one relayed), 10% loss on every link,
// mid-game, the host's process dies without a word. Everyone must land back
// in the lobby browser with the reason on screen, the dead lobby must leave
// the matchmaker's list, and the survivors must be able to play again.

#include <gtest/gtest.h>

#include "support/world.hpp"

namespace p2p::client {
namespace {

using namespace std::chrono_literals;
using platform::Address;
using test::ClientNode;
using test::NatType;

constexpr Address kMatchmaker = Address::from_octets(203, 0, 113, 100, 9000);
constexpr std::uint32_t kHomeA = Address::from_octets(203, 0, 113, 10, 0).ip();
constexpr std::uint32_t kHomeB = Address::from_octets(198, 51, 100, 20, 0).ip();
constexpr std::uint32_t kHotspot = Address::from_octets(198, 51, 100, 30, 0).ip();
constexpr Address kAlice = Address::from_octets(192, 168, 1, 10, 7777);  // behind home A
constexpr Address kBob = Address::from_octets(10, 0, 0, 5, 50001);       // behind home B
constexpr Address kCarol = Address::from_octets(172, 20, 10, 2, 50002);  // phone hotspot
constexpr Address kDave = Address::from_octets(203, 0, 113, 77, 50003);  // public address

class ResilienceTest : public ::testing::Test {
  protected:
    ResilienceTest() : mm{world.add_matchmaker(kMatchmaker)} {
        world.net.put_behind_nat(kAlice, world.net.add_nat(kHomeA, NatType::PortRestrictedCone));
        world.net.put_behind_nat(kBob, world.net.add_nat(kHomeB, NatType::PortRestrictedCone));
        world.net.put_behind_nat(kCarol, world.net.add_nat(kHotspot, NatType::Symmetric));
    }

    ClientNode& player(Address address, std::string name, std::uint32_t seed) {
        return world.add_client(address, std::move(name), kMatchmaker,
                                transport::NetSimConfig{.loss = 0.10,
                                                        .latency = 40ms,
                                                        .jitter = 10ms,
                                                        .seed = seed});
    }

    void say(ClientNode& c, std::string_view line) { c.app().handle_line(line, world.now()); }

    bool wait_for(const ClientNode& c, std::string_view text, platform::Duration limit = 10s) {
        return world.run_until([&] { return c.saw(text); }, limit);
    }

    test::World world;
    test::MatchmakerNode& mm;
};

TEST_F(ResilienceTest, KilledHostMidGameSendsEveryoneBackAndTheyCanPlayAgain) {
    auto& alice = player(kAlice, "alice", 1);
    auto& bob = player(kBob, "bob", 2);
    auto& carol = player(kCarol, "carol", 3);
    auto& dave = player(kDave, "dave", 4);
    const std::vector<ClientNode*> guests{&bob, &carol, &dave};

    say(alice, "/create friday");
    ASSERT_TRUE(wait_for(alice, "is listed")) << alice.dump();
    for (auto* g : guests) {
        say(*g, "/join friday");
        ASSERT_TRUE(wait_for(*g, "joined the lobby", 15s)) << g->dump();
    }
    EXPECT_TRUE(carol.saw("relaying through the matchmaker")) << "the hotspot can't punch";

    for (auto* g : guests) {
        say(*g, "/ready");
    }
    ASSERT_TRUE(world.run_until([&] { return alice.app().lobby()->all_ready(); }, 10s));
    say(alice, "/start");
    for (auto* g : guests) {
        ASSERT_TRUE(world.run_until(
            [&] { return g->app().lobby() != nullptr && g->app().lobby()->playing(); }, 10s))
            << g->dump();
        say(*g, "/move r");
    }
    world.run(2s);

    // kill -9: no Leave, no Disconnect, no CloseLobby.
    alice.kill();
    const auto killed_at = world.now();
    for (auto* g : guests) {
        ASSERT_TRUE(wait_for(*g, "lost connection to host: timed out", 7s)) << g->dump();
        // 5 s from the last packet heard, which was at most a moment before.
        EXPECT_LE(world.now() - killed_at, platform::Duration{5100ms});
    }
    world.run(100ms);
    for (auto* g : guests) {
        EXPECT_EQ(g->app().state(), App::State::Idle) << g->dump();
        EXPECT_FALSE(g->app().finished()) << "back to the browser, not exiting";
        ASSERT_TRUE(g->app().notice().has_value()) << "the browser shows why";
        EXPECT_EQ(g->app().notice()->kind, LogLine::Kind::Error);
        EXPECT_NE(g->app().notice()->text.find("timed out"), std::string::npos);
    }

    // The dead lobby leaves the list once its heartbeats stop for 15 s.
    ASSERT_TRUE(world.run_until([&] { return mm.server().lobbies().size() == 0; }, 16s));
    EXPECT_GE(world.now() - killed_at, platform::Duration{10s});
    say(bob, "/list");
    ASSERT_TRUE(wait_for(bob, "no open lobbies")) << bob.dump();

    // Life goes on: bob hosts, the others (relayed carol included) join.
    say(bob, "/create saturday");
    ASSERT_TRUE(wait_for(bob, "is listed")) << bob.dump();
    for (auto* g : {&carol, &dave}) {
        say(*g, "/join saturday");
        // Their second join (the log still holds the first).
        ASSERT_TRUE(world.run_until([&] { return g->count("joined the lobby") == 2; }, 15s))
            << g->dump();
    }
    say(carol, "still here");
    EXPECT_TRUE(wait_for(dave, "<carol> still here")) << dave.dump();
}

/// The host side of the same failure: a player's process dies mid-game.
/// The host drops them after the timeout, the room carries on, and the
/// lobby's player count on the matchmaker goes back down.
TEST_F(ResilienceTest, KilledPlayerIsDroppedAndTheRoomCarriesOn) {
    auto& alice = player(kAlice, "alice", 5);
    auto& bob = player(kBob, "bob", 6);
    auto& carol = player(kCarol, "carol", 7);
    say(alice, "/create friday");
    ASSERT_TRUE(wait_for(alice, "is listed")) << alice.dump();
    for (auto* g : {&bob, &carol}) {
        say(*g, "/join friday");
        ASSERT_TRUE(wait_for(*g, "joined the lobby", 15s)) << g->dump();
    }
    ASSERT_TRUE(world.run_until(
        [&] { return mm.server().lobbies().list("", 0, 16).lobbies.at(0)->player_count == 3; },
        5s));

    carol.kill();
    ASSERT_TRUE(wait_for(alice, "carol left (timed out)", 7s)) << alice.dump();
    ASSERT_TRUE(wait_for(bob, "carol left (timed out)", 5s)) << bob.dump();
    EXPECT_TRUE(world.run_until(
        [&] { return mm.server().lobbies().list("", 0, 16).lobbies.at(0)->player_count == 2; },
        5s));

    say(bob, "still playing");
    EXPECT_TRUE(wait_for(alice, "<bob> still playing")) << alice.dump();
}

}  // namespace
}  // namespace p2p::client

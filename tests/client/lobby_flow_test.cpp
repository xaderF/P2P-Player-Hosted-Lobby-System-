// Phase 4: create, list and join lobbies through the matchmaker, then chat.
// The matchmaker, host and players all run in-process on a simulated network.

#include <gtest/gtest.h>

#include "support/world.hpp"

namespace p2p::client {
namespace {

using namespace std::chrono_literals;
using platform::Address;
using test::ClientNode;

constexpr Address kMatchmaker = Address::from_octets(203, 0, 113, 100, 9000);
constexpr Address kAlice = Address::from_octets(198, 51, 100, 1, 7777);
constexpr Address kBob = Address::from_octets(198, 51, 100, 2, 50001);
constexpr Address kCarol = Address::from_octets(198, 51, 100, 3, 50002);

class LobbyFlowTest : public ::testing::Test {
  protected:
    LobbyFlowTest() : mm{world.add_matchmaker(kMatchmaker)} {}

    ClientNode& player(Address address, std::string name,
                       std::optional<transport::NetSimConfig> sim = std::nullopt) {
        return world.add_client(address, std::move(name), kMatchmaker, sim);
    }

    void say(ClientNode& c, std::string_view line) { c.app().handle_line(line, world.now()); }

    bool wait_for(const ClientNode& c, std::string_view text, platform::Duration limit = 5s) {
        return world.run_until([&] { return c.saw(text); }, limit);
    }

    ClientNode& hosted_lobby(std::string_view command = "/create friday") {
        auto& alice = player(kAlice, "alice");
        say(alice, command);
        EXPECT_TRUE(wait_for(alice, "is listed")) << alice.dump();
        return alice;
    }

    test::World world;
    test::MatchmakerNode& mm;
};

// The Phase 4 exit criterion: create → list → join → INTRODUCE → chat.
TEST_F(LobbyFlowTest, CreateListJoinAndChat) {
    auto& alice = hosted_lobby();
    EXPECT_EQ(alice.app().state(), App::State::Hosting);
    EXPECT_EQ(mm.server().lobbies().size(), 1U);

    auto& bob = player(kBob, "bob");
    say(bob, "/list");
    ASSERT_TRUE(wait_for(bob, "friday  1/4")) << bob.dump();

    say(bob, "/join friday");
    ASSERT_TRUE(wait_for(bob, "joined the lobby")) << bob.dump();
    EXPECT_TRUE(bob.saw("matchmaker introduced us to the host at " + kAlice.to_string()));
    EXPECT_TRUE(alice.saw(kBob.to_string() + " is joining via the matchmaker"));
    EXPECT_TRUE(alice.saw("bob joined"));
    EXPECT_EQ(bob.app().state(), App::State::InRoom);

    say(bob, "hi from the matchmaker path");
    ASSERT_TRUE(wait_for(alice, "<bob> hi from the matchmaker path"));
    say(alice, "welcome");
    ASSERT_TRUE(wait_for(bob, "<alice> welcome"));
}

TEST_F(LobbyFlowTest, JoinByNumericId) {
    hosted_lobby();
    const auto id = mm.server().lobbies().list("", 0, 16).lobbies.at(0)->id;

    auto& bob = player(kBob, "bob");
    say(bob, "/join " + std::to_string(id));
    EXPECT_TRUE(wait_for(bob, "joined the lobby")) << bob.dump();
}

TEST_F(LobbyFlowTest, ListShowsUpdatedPlayerCount) {
    hosted_lobby();
    auto& bob = player(kBob, "bob");
    say(bob, "/join friday");
    ASSERT_TRUE(wait_for(bob, "joined the lobby"));
    world.run(1500ms);  // at least one heartbeat with the new count

    auto& carol = player(kCarol, "carol");
    say(carol, "/list fri");
    EXPECT_TRUE(wait_for(carol, "friday  2/4")) << carol.dump();
}

TEST_F(LobbyFlowTest, PasswordProtectedLobby) {
    hosted_lobby("/create vault sesame");
    auto& bob = player(kBob, "bob");

    say(bob, "/list");
    ASSERT_TRUE(wait_for(bob, "vault  1/4  [password]")) << bob.dump();

    say(bob, "/join vault wrong");
    ASSERT_TRUE(wait_for(bob, "could not join: wrong password")) << bob.dump();
    EXPECT_EQ(bob.app().state(), App::State::Idle);

    say(bob, "/join vault sesame");
    EXPECT_TRUE(wait_for(bob, "joined the lobby")) << bob.dump();
}

TEST_F(LobbyFlowTest, UnknownLobbyName) {
    hosted_lobby();
    auto& bob = player(kBob, "bob");
    say(bob, "/join saturday");
    EXPECT_TRUE(wait_for(bob, "no lobby named 'saturday'")) << bob.dump();
    EXPECT_EQ(bob.app().state(), App::State::Idle);
}

TEST_F(LobbyFlowTest, HostLeavingUnlistsTheLobbyAndSendsPlayersBack) {
    auto& alice = hosted_lobby();
    auto& bob = player(kBob, "bob");
    say(bob, "/join friday");
    ASSERT_TRUE(wait_for(bob, "joined the lobby"));

    say(alice, "/leave");
    world.run(100ms);
    EXPECT_EQ(mm.server().lobbies().size(), 0U);
    EXPECT_TRUE(bob.saw("host left: host closed the lobby"));
    EXPECT_TRUE(bob.saw("back in the lobby browser"));
    EXPECT_EQ(bob.app().state(), App::State::Idle);
    EXPECT_FALSE(bob.app().finished()) << "with a matchmaker, players return to the browser";
}

TEST_F(LobbyFlowTest, KilledHostsLobbyExpires) {
    auto& alice = hosted_lobby();
    alice.kill();
    world.run(14s, 50ms);
    EXPECT_EQ(mm.server().lobbies().size(), 1U);
    world.run(2s, 50ms);
    EXPECT_EQ(mm.server().lobbies().size(), 0U);
}

TEST_F(LobbyFlowTest, RequestsAreRetriedOverALossyLink) {
    hosted_lobby();
    // 25% loss each way: a request and its reply both survive only ~56% of
    // the time, so a single attempt would often fail. Six attempts fail
    // together 0.44^6 ≈ 0.7% of the time (measured: 3 in 400 across seeds);
    // the seed is fixed so this test is deterministic.
    auto& bob = player(kBob, "bob", transport::NetSimConfig{.loss = 0.25, .seed = 4});
    const auto requests_before = mm.server().stats().requests;
    for (int i = 0; i < 5; ++i) {
        say(bob, "/list");
        ASSERT_TRUE(world.run_until(
            [&] {
                return bob.count("friday  1/4") > static_cast<std::size_t>(i) ||
                       bob.saw("not responding");
            },
            5s));
    }
    EXPECT_EQ(bob.count("friday  1/4"), 5U) << bob.dump();
    EXPECT_GT(mm.server().stats().requests - requests_before, 5U) << "some requests needed retries";
}

TEST_F(LobbyFlowTest, MatchmakerNotRespondingIsReported) {
    auto& bob =
        world.add_client(kBob, "bob", Address::from_octets(192, 0, 2, 1, 9000));  // nobody there
    say(bob, "/list");
    ASSERT_TRUE(wait_for(bob, "could not list lobbies: matchmaker not responding", 5s))
        << bob.dump();
}

TEST_F(LobbyFlowTest, CommandsCheckState) {
    auto& alice = hosted_lobby();
    say(alice, "/join something");
    EXPECT_TRUE(alice.saw("leave your current lobby first"));

    auto& bob = player(kBob, "bob");
    say(bob, "chatting into the void");
    EXPECT_TRUE(bob.saw("you're not in a lobby"));
    say(bob, "/create");
    EXPECT_TRUE(bob.saw("usage: /create"));
    say(bob, "/frobnicate");
    EXPECT_TRUE(bob.saw("unknown command /frobnicate"));
    say(bob, "/help");
    EXPECT_TRUE(bob.saw("/join <id|name> [password]"));
}

TEST_F(LobbyFlowTest, NoMatchmakerConfigured) {
    auto& lone = world.add_client(kBob, "lone", std::nullopt);
    lone.app().handle_line("/list", world.now());
    EXPECT_TRUE(lone.saw("no matchmaker configured"));
}

}  // namespace
}  // namespace p2p::client

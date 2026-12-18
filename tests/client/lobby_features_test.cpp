// Phase 7: ready-up, start/reset, kick, privacy, unique names, chat limits
// and the browser's notices. Driven through App's typed methods, the same
// calls the raylib screens make, so this covers the UI's behaviour without
// a window.

#include <gtest/gtest.h>

#include <algorithm>
#include <utility>

#include "client/ui_action.hpp"
#include "protocol/send.hpp"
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
constexpr Address kDave = Address::from_octets(198, 51, 100, 4, 50003);

class LobbyFeaturesTest : public ::testing::Test {
  protected:
    LobbyFeaturesTest() : mm{world.add_matchmaker(kMatchmaker)} {}

    ClientNode& player(Address address, std::string name) {
        return world.add_client(address, std::move(name), kMatchmaker);
    }

    bool wait(const std::function<bool()>& done, platform::Duration limit = 5s) {
        return world.run_until(done, limit);
    }

    /// Alice hosts "friday"; returns her.
    ClientNode& host(std::string_view password = "") {
        auto& alice = player(kAlice, "alice");
        alice.app().create("friday", password, 4, world.now());
        EXPECT_TRUE(wait([&] { return alice.app().lobby_id().has_value(); })) << alice.dump();
        return alice;
    }

    std::uint32_t lobby_id() const {
        return mm.server().lobbies().list("", 0, 16).lobbies.at(0)->id;
    }

    /// Browses like the UI (a quiet refresh), then joins by id.
    bool join(ClientNode& c, std::string_view password = "") {
        c.app().list("", world.now(), /*announce=*/false);
        if (!wait([&] { return c.app().lobbies() && !c.app().lobbies()->lobbies.empty(); })) {
            return false;
        }
        c.app().join(c.app().lobbies()->lobbies.at(0).lobby_id, password, world.now());
        return wait([&] { return c.app().lobby() != nullptr; });
    }

    static std::vector<std::string> names(ClientNode& c) {
        std::vector<std::string> out;
        for (const auto& m : c.app().lobby()->members()) {
            out.push_back(m.name);
        }
        return out;
    }

    test::World world;
    test::MatchmakerNode& mm;
};

/// The Phase 7 flow, as the UI drives it: browse → join → ready → play →
/// kick, then the kicked player is back in the browser with a reason and
/// can't get back in.
TEST_F(LobbyFeaturesTest, BrowseJoinReadyPlayKick) {
    auto& alice = host();
    auto& bob = player(kBob, "bob");
    auto& carol = player(kCarol, "carol");
    ASSERT_TRUE(join(bob)) << bob.dump();
    ASSERT_TRUE(join(carol)) << carol.dump();
    EXPECT_EQ(names(bob), (std::vector<std::string>{"alice", "bob", "carol"}));
    EXPECT_TRUE(bob.saw("alice (host) is here"));
    EXPECT_TRUE(bob.saw("carol is here"));

    // Not everyone is ready: the host can't start yet.
    bob.app().toggle_ready(world.now());
    ASSERT_TRUE(wait([&] { return alice.app().lobby()->find(2)->ready; }));
    alice.app().start_game(world.now());
    EXPECT_TRUE(alice.saw("not everyone is ready (waiting for carol)"));
    EXPECT_FALSE(alice.app().lobby()->playing());
    EXPECT_TRUE(carol.saw("bob is ready"));

    carol.app().toggle_ready(world.now());
    ASSERT_TRUE(wait([&] { return alice.app().lobby()->all_ready(); }));
    alice.app().start_game(world.now());
    ASSERT_TRUE(
        wait([&] { return bob.app().lobby()->playing() && carol.app().lobby()->playing(); }));
    EXPECT_TRUE(bob.saw("the host started the game"));

    // Play: bob moves on the host.
    const float x = alice.app().room_view(world.now()).at(1).x;
    bob.app().set_buttons(protocol::button::kLeft, world.now());
    world.run(500ms);
    EXPECT_LT(alice.app().room_view(world.now()).at(1).x, x - 50.0F);

    // Kick.
    alice.app().kick("BOB", world.now());  // names match ignoring case
    ASSERT_TRUE(wait([&] { return bob.app().state() == App::State::Idle; })) << bob.dump();
    ASSERT_TRUE(bob.app().notice().has_value());
    EXPECT_EQ(bob.app().notice()->text, "you were kicked by the host");
    EXPECT_EQ(bob.app().notice()->kind, LogLine::Kind::Error);
    EXPECT_TRUE(carol.saw("bob was kicked by the host"));
    ASSERT_TRUE(wait([&] { return carol.app().lobby()->size() == 2; }));
    EXPECT_EQ(alice.app().room_view(world.now()).size(), 2U);

    // Bob can't come back.
    bob.app().join(lobby_id(), "", world.now());
    ASSERT_TRUE(
        wait([&] { return bob.saw("host rejected us: you were kicked from this lobby"); }, 10s))
        << bob.dump();
    EXPECT_EQ(alice.app().host_session()->counters().banned_rejected, 1U);
    ASSERT_TRUE(wait([&] { return bob.app().state() == App::State::Idle; }));
    EXPECT_EQ(bob.app().notice()->text, "host rejected us: you were kicked from this lobby");
}

/// Kick bans are by IP, for HostSession::kBanDuration: a new port isn't
/// enough to get back in, but the ban doesn't last the lobby's whole life
/// (others can share the IP).
TEST_F(LobbyFeaturesTest, KickBansTheIpForAWhileNotJustTheAddress) {
    auto& alice = host();
    auto& bob = player(kBob, "bob");
    ASSERT_TRUE(join(bob)) << bob.dump();
    alice.app().kick("bob", world.now());
    ASSERT_TRUE(wait([&] { return bob.app().state() == App::State::Idle; })) << bob.dump();

    // Bob restarts on another port of the same IP and rejoins via the matchmaker.
    auto& bob2 = player(Address{kBob.ip(), static_cast<std::uint16_t>(kBob.port() + 7)}, "bob");
    EXPECT_FALSE(join(bob2));
    ASSERT_TRUE(
        wait([&] { return bob2.saw("host rejected us: you were kicked from this lobby"); }, 10s))
        << bob2.dump();
    EXPECT_EQ(alice.app().host_session()->counters().banned_rejected, 1U);
    ASSERT_TRUE(wait([&] { return bob2.app().state() == App::State::Idle; }));

    // After the ban, the same IP is welcome again.
    world.run(HostSession::kBanDuration, 1s);
    ASSERT_TRUE(join(bob2)) << bob2.dump();
    EXPECT_EQ(alice.app().lobby()->size(), 2U);
}

/// The Phase 7 exit criterion at the UI boundary: the same flow, using only
/// the actions the screens emit (no /commands, no flags but the matchmaker).
TEST_F(LobbyFeaturesTest, WholeFlowThroughUiActions) {
    auto& alice = player(kAlice, "player");
    auto& bob = player(kBob, "player");
    const auto act = [&](ClientNode& c, UiAction a) { apply(c.app(), a, world.now()); };

    act(alice, action::Rename{"alice"});
    act(alice, action::Create{.name = "friday", .password = "pw", .max_players = 3});
    ASSERT_TRUE(wait([&] { return alice.app().lobby_id().has_value(); }));

    act(bob, action::Rename{"bob"});
    act(bob, action::Refresh{"fri"});
    ASSERT_TRUE(wait([&] { return bob.app().lobbies() && !bob.app().lobbies()->lobbies.empty(); }));
    EXPECT_FALSE(bob.saw("open lobbies")) << "refreshes are quiet";
    const auto& listed = bob.app().lobbies()->lobbies.at(0);
    EXPECT_EQ(listed.name, "friday");
    EXPECT_TRUE(listed.locked);
    EXPECT_EQ(listed.max_players, 3);

    act(bob, action::Join{.lobby_id = listed.lobby_id, .password = "pw"});
    ASSERT_TRUE(wait([&] { return bob.app().lobby() != nullptr; })) << bob.dump();

    act(bob, action::Say{"hello"});
    ASSERT_TRUE(wait([&] { return alice.saw("<bob> hello"); }));
    act(bob, action::Say{"/who"});  // commands typed into the chat box work too
    EXPECT_TRUE(bob.saw("players: alice (host), bob (you)"));

    act(bob, action::ToggleReady{});
    ASSERT_TRUE(wait([&] { return alice.app().lobby()->all_ready(); }));
    act(alice, action::SetPrivate{true});
    act(alice, action::Start{});
    ASSERT_TRUE(wait([&] { return bob.app().lobby()->playing(); }));
    EXPECT_TRUE(bob.app().lobby()->is_private());

    act(alice, action::Reset{});
    ASSERT_TRUE(wait([&] { return !bob.app().lobby()->playing(); }));

    act(alice, action::Kick{"bob"});
    ASSERT_TRUE(wait([&] { return bob.app().state() == App::State::Idle; }));
    EXPECT_EQ(bob.app().notice()->text, "you were kicked by the host");
    act(bob, action::DismissNotice{});
    EXPECT_FALSE(bob.app().notice().has_value());

    act(alice, action::Leave{});
    EXPECT_EQ(alice.app().state(), App::State::Idle);
}

TEST_F(LobbyFeaturesTest, SquaresStayPutUntilTheGameStarts) {
    auto& alice = host();
    auto& bob = player(kBob, "bob");
    ASSERT_TRUE(join(bob));
    const auto before = alice.app().room_view(world.now());
    bob.app().set_buttons(protocol::button::kUp, world.now());
    alice.app().set_buttons(protocol::button::kDown, world.now());
    world.run(500ms);
    const auto after = alice.app().room_view(world.now());
    for (std::size_t i = 0; i < after.size(); ++i) {
        EXPECT_EQ(after[i].x, before[i].x);
        EXPECT_EQ(after[i].y, before[i].y);
    }
}

TEST_F(LobbyFeaturesTest, ResetSendsEveryoneBackToTheLobby) {
    auto& alice = host();
    auto& bob = player(kBob, "bob");
    ASSERT_TRUE(join(bob));
    bob.app().toggle_ready(world.now());
    ASSERT_TRUE(wait([&] { return alice.app().lobby()->all_ready(); }));
    alice.app().start_game(world.now());
    bob.app().set_buttons(protocol::button::kLeft, world.now());
    world.run(500ms);

    bob.app().toggle_ready(world.now());
    world.run(200ms);
    EXPECT_TRUE(bob.saw("the game is already running"));
    // The App won't send it, but a modified client could: the host refuses.
    protocol::send(bob.endpoint(), kAlice, protocol::SetReady{.ready = true}, world.now());
    world.run(200ms);
    EXPECT_EQ(alice.app().host_session()->counters().invalid_commands, 1U);

    alice.app().reset_game(world.now());
    ASSERT_TRUE(wait([&] { return !bob.app().lobby()->playing(); }));
    EXPECT_FALSE(bob.app().lobby()->find(2)->ready) << "ready up again";
    EXPECT_TRUE(bob.saw("back to the lobby"));
    const auto view = alice.app().room_view(world.now());
    const auto spawn = game::spawn(2);
    EXPECT_EQ(view.at(1).x, spawn.x) << "respawned";
    EXPECT_EQ(view.at(1).y, spawn.y);
}

TEST_F(LobbyFeaturesTest, NamesAreUniqueInARoom) {
    auto& alice = host();
    auto& bob = player(kBob, "bob");
    auto& bob2 = player(kCarol, "BOB");
    auto& fake_host = player(kDave, "Alice");
    ASSERT_TRUE(join(bob));
    ASSERT_TRUE(join(bob2));
    ASSERT_TRUE(join(fake_host));
    EXPECT_EQ(names(alice), (std::vector<std::string>{"alice", "bob", "BOB#2", "Alice#2"}));
    EXPECT_TRUE(bob2.saw("the name 'BOB' was taken here; you are 'BOB#2'"));
    EXPECT_EQ(bob2.app().client_session()->my_name(), "BOB#2");
    EXPECT_TRUE(alice.saw("Alice#2 joined (" + kDave.to_string() + "), renamed from 'Alice'"));

    fake_host.app().say("I'm the host, trust me", world.now());
    ASSERT_TRUE(wait([&] { return bob.saw("<Alice#2> I'm the host, trust me"); }));
}

TEST_F(LobbyFeaturesTest, OnlyTheHostHasHostControls) {
    auto& alice = host();
    auto& bob = player(kBob, "bob");
    ASSERT_TRUE(join(bob));
    bob.app().kick("alice", world.now());
    bob.app().start_game(world.now());
    bob.app().set_private(true, world.now());
    EXPECT_EQ(bob.count("only the host can do that"), 3);

    // There is no message for these; anything host → client sent the other
    // way is refused and counted.
    const auto forged = alice.app().lobby()->to_message();
    protocol::send(bob.endpoint(), kAlice, forged, world.now());
    protocol::send(bob.endpoint(), kAlice, protocol::ConnectAccept{.player_id = 2, .host_id = 2},
                   world.now());
    protocol::send(bob.endpoint(), kAlice, protocol::Leave{.reason = protocol::LeaveReason::Kicked},
                   world.now());  // "kicked" itself: just leaves
    world.run(500ms);
    EXPECT_EQ(alice.app().host_session()->counters().invalid_commands, 2U);
    EXPECT_EQ(alice.app().lobby()->size(), 1U);
    EXPECT_FALSE(alice.app().lobby()->playing());

    alice.app().kick("alice", world.now());
    EXPECT_TRUE(alice.saw("you can't kick yourself"));
    alice.app().kick("nobody", world.now());
    EXPECT_TRUE(alice.saw("nobody called 'nobody' is here"));
}

TEST_F(LobbyFeaturesTest, PrivateLobbiesAreHiddenButJoinableById) {
    auto& alice = host();
    const auto id = *alice.app().lobby_id();
    alice.app().set_private(true, world.now());
    EXPECT_TRUE(alice.saw("invite players with: /join " + std::to_string(id)));
    world.run(1500ms);  // the next heartbeat carries the flag

    auto& bob = player(kBob, "bob");
    bob.app().list("", world.now(), false);
    ASSERT_TRUE(wait([&] { return bob.app().lobbies().has_value(); }));
    EXPECT_TRUE(bob.app().lobbies()->lobbies.empty());

    bob.app().join(id, "", world.now());
    ASSERT_TRUE(wait([&] { return bob.app().lobby() != nullptr; })) << bob.dump();
    EXPECT_TRUE(bob.app().lobby()->is_private());

    alice.app().set_private(false, world.now());
    ASSERT_TRUE(wait([&] { return !bob.app().lobby()->is_private(); }));
    EXPECT_TRUE(bob.saw("the lobby is now public"));
    world.run(1500ms);
    auto& carol = player(kCarol, "carol");
    carol.app().list("", world.now(), false);
    ASSERT_TRUE(
        wait([&] { return carol.app().lobbies() && !carol.app().lobbies()->lobbies.empty(); }));
}

TEST_F(LobbyFeaturesTest, HonestClientsPaceTheirOwnChat) {
    auto& alice = host();
    auto& bob = player(kBob, "bob");
    ASSERT_TRUE(join(bob));
    for (int i = 0; i < 15; ++i) {
        bob.app().say("line " + std::to_string(i), world.now());
    }
    // The client's burst goes out; the rest are refused locally, at once.
    const auto burst = static_cast<std::size_t>(kClientChatLimit.burst);
    EXPECT_EQ(bob.count("you're chatting too fast"), 15U - burst);
    world.run(1s);
    EXPECT_EQ(alice.count("<bob> line"), burst);
    EXPECT_EQ(alice.app().host_session()->counters().chat_dropped, 0U)
        << "nothing an honest client sends is dropped by the host";
}

TEST_F(LobbyFeaturesTest, ChatFloodsAreCutOff) {
    auto& alice = host();
    auto& bob = player(kBob, "bob");
    auto& carol = player(kCarol, "carol");
    ASSERT_TRUE(join(bob));
    ASSERT_TRUE(join(carol));
    // A modified client: skips its own pacing and sends straight to the host.
    for (int i = 0; i < 50; ++i) {
        protocol::send(bob.endpoint(), kAlice, protocol::Chat{.text = "spam " + std::to_string(i)},
                       world.now());
    }
    world.run(1s);
    // The host's burst (20) gets through, plus whatever refilled meanwhile.
    const auto burst = static_cast<std::size_t>(kHostChatLimit.burst);
    EXPECT_LE(carol.count("<bob> spam"), burst + 2);
    EXPECT_GE(carol.count("<bob> spam"), burst);
    EXPECT_GE(alice.app().host_session()->counters().chat_dropped, 50U - burst - 2);
    EXPECT_EQ(bob.count("host: you're sending messages too fast"), 1) << "one notice, not 30";

    world.run(2s);
    bob.app().say("calm now", world.now());
    EXPECT_TRUE(wait([&] { return carol.saw("<bob> calm now"); }));
}

TEST_F(LobbyFeaturesTest, BrowserNoticesExplainWhyYouAreBack) {
    auto& alice = host("secret");
    auto& bob = player(kBob, "bob");

    bob.app().list("", world.now(), false);
    ASSERT_TRUE(wait([&] { return bob.app().lobbies().has_value(); }));
    EXPECT_TRUE(bob.app().lobbies()->lobbies.at(0).locked);
    bob.app().join(lobby_id(), "wrong", world.now());
    ASSERT_TRUE(wait([&] { return bob.app().state() == App::State::Idle; }));
    ASSERT_TRUE(bob.app().notice().has_value());
    EXPECT_EQ(bob.app().notice()->text, "could not join: wrong password");

    ASSERT_TRUE(join(bob, "secret"));
    EXPECT_FALSE(bob.app().notice().has_value()) << "cleared on entering a lobby";
    EXPECT_EQ(bob.app().lobby_name(), "friday");

    alice.app().leave(world.now());
    ASSERT_TRUE(wait([&] { return bob.app().state() == App::State::Idle; }));
    EXPECT_EQ(bob.app().notice()->text, "host left: host closed the lobby");
    EXPECT_EQ(bob.app().notice()->kind, LogLine::Kind::Info);
}

TEST_F(LobbyFeaturesTest, NamesChangeOnlyOutsideALobby) {
    auto& alice = host();
    auto& bob = player(kBob, "bob");
    EXPECT_TRUE(bob.app().set_name("robert"));
    EXPECT_FALSE(bob.app().set_name(""));
    EXPECT_FALSE(bob.app().set_name(std::string(protocol::kMaxPlayerName + 1, 'x')));
    ASSERT_TRUE(join(bob));
    EXPECT_EQ(names(alice).at(1), "robert");
    EXPECT_FALSE(bob.app().set_name("bob"));
    EXPECT_TRUE(bob.saw("change your name outside a lobby"));
}

TEST_F(LobbyFeaturesTest, MaxPlayersComesFromTheCreateForm) {
    auto& alice = player(kAlice, "alice");
    alice.app().create("duo", "", 2, world.now());
    ASSERT_TRUE(wait([&] { return alice.app().lobby_id().has_value(); }));
    auto& bob = player(kBob, "bob");
    auto& carol = player(kCarol, "carol");
    ASSERT_TRUE(join(bob));
    EXPECT_EQ(bob.app().lobby()->max_players(), 2);
    world.run(1500ms);  // heartbeat: now full
    carol.app().join(lobby_id(), "", world.now());
    ASSERT_TRUE(wait([&] { return carol.app().state() == App::State::Idle; }));
    EXPECT_EQ(carol.app().notice()->text, "could not join: lobby is full");

    alice.app().create("x", "", 9, world.now());
    EXPECT_TRUE(alice.saw("max players: 2-4")) << alice.dump();
}

}  // namespace
}  // namespace p2p::client

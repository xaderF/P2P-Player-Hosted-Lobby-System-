// Phase 3: hosts and clients chatting over direct connections (no
// matchmaker), on a simulated network with a fake clock.

#include <gtest/gtest.h>

#include "protocol/password.hpp"
#include "protocol/send.hpp"
#include "support/world.hpp"

namespace p2p::client {
namespace {

using namespace std::chrono_literals;
using platform::Address;
using test::ClientNode;

constexpr Address kAlice = Address::from_octets(10, 0, 0, 1, 7777);
constexpr Address kBob = Address::from_octets(10, 0, 0, 2, 50001);
constexpr Address kCarol = Address::from_octets(10, 0, 0, 3, 50002);

class DirectChatTest : public ::testing::Test {
  protected:
    /// alice hosts; others connect to her.
    ClientNode& start_host(std::uint32_t password = 0) {
        auto& host = world.add_client(kAlice, "alice", std::nullopt, sim);
        host.app().host(password, world.now());
        return host;
    }

    ClientNode& join(Address address, std::string name, std::uint32_t password = 0) {
        auto& c = world.add_client(address, std::move(name), std::nullopt, sim);
        c.app().connect(kAlice, password, world.now());
        return c;
    }

    bool joined(const ClientNode& c) {
        return world.run_until([&] { return c.saw("joined the lobby"); }, 5s);
    }

    test::World world;
    std::optional<transport::NetSimConfig> sim;
};

TEST_F(DirectChatTest, ClientJoinsAndBothSidesChat) {
    auto& alice = start_host();
    auto& bob = join(kBob, "bob");
    ASSERT_TRUE(joined(bob)) << bob.dump();
    EXPECT_TRUE(alice.saw("bob joined"));
    EXPECT_TRUE(bob.saw("alice (host) is here"));

    bob.app().handle_line("hi alice", world.now());
    alice.app().handle_line("hey bob", world.now());
    world.run(100ms);

    EXPECT_TRUE(alice.saw("<bob> hi alice"));
    EXPECT_TRUE(bob.saw("<bob> hi alice"))
        << "the host echoes chat back, so everyone sees one order";
    EXPECT_TRUE(bob.saw("<alice> hey bob"));
    EXPECT_TRUE(alice.saw("<alice> hey bob"));
}

TEST_F(DirectChatTest, ThreePlayersSeeEachOther) {
    auto& alice = start_host();
    auto& bob = join(kBob, "bob");
    ASSERT_TRUE(joined(bob));
    auto& carol = join(kCarol, "carol");
    ASSERT_TRUE(joined(carol));

    EXPECT_TRUE(carol.saw("alice (host) is here"));
    EXPECT_TRUE(carol.saw("bob is here"));
    EXPECT_TRUE(bob.saw("carol is here"));

    bob.app().handle_line("hello everyone", world.now());
    world.run(100ms);
    EXPECT_TRUE(alice.saw("<bob> hello everyone"));
    EXPECT_TRUE(carol.saw("<bob> hello everyone"));

    carol.app().handle_line("/who", world.now());
    EXPECT_TRUE(carol.saw("players: alice (host), bob, carol (you)")) << carol.dump();
}

TEST_F(DirectChatTest, ChatArrivesInOrderOverALossyNetwork) {
    sim = transport::NetSimConfig{.loss = 0.20, .latency = 30ms, .jitter = 20ms};
    auto& alice = start_host();
    auto& bob = join(kBob, "bob");
    ASSERT_TRUE(joined(bob)) << bob.dump();

    // 4 lines/s: a fast typist, but inside the host's chat budget (5/s).
    for (int i = 0; i < 20; ++i) {
        bob.app().handle_line("msg " + std::to_string(i), world.now());
        world.run(250ms);
    }
    ASSERT_TRUE(world.run_until([&] { return alice.count("<bob> msg") == 20; }, 20s))
        << alice.dump() << "--- bob:\n"
        << bob.dump() << "DBG";

    int expected = 0;
    for (const auto& line : alice.log()) {
        if (line.text.starts_with("<bob> msg ")) {
            EXPECT_EQ(line.text, "<bob> msg " + std::to_string(expected++));
        }
    }
}

/// The scenario above on one seed proves little: the transport's resend
/// timing (RTT estimate, backoff) and the host's chat limiter interact,
/// and a bad combination only shows on unlucky loss patterns. Sweep seeds.
/// (2026-12-17: RTT samples inflated by delayed acks, then a stall's
/// backlog tripping the host's limiter, each failed a few seeds in 200.)
TEST_F(DirectChatTest, LossyChatHoldsAcrossManyLossPatterns) {
    for (std::uint32_t seed = 1; seed <= 30; ++seed) {
        test::World w;
        const transport::NetSimConfig a{
            .loss = 0.20, .latency = 30ms, .jitter = 20ms, .seed = seed};
        auto b = a;
        b.seed = seed * 7919U;
        auto& host = w.add_client(kAlice, "alice", std::nullopt, a);
        host.app().host(0, w.now());
        auto& guest = w.add_client(kBob, "bob", std::nullopt, b);
        guest.app().connect(kAlice, 0, w.now());
        ASSERT_TRUE(w.run_until([&] { return guest.saw("joined the lobby"); }, 5s))
            << "seed " << seed << "\n"
            << guest.dump();
        for (int i = 0; i < 20; ++i) {
            guest.app().handle_line("msg " + std::to_string(i), w.now());
            w.run(250ms);
        }
        ASSERT_TRUE(w.run_until([&] { return host.count("<bob> msg") == 20; }, 20s))
            << "seed " << seed << "\n"
            << host.dump();
        EXPECT_FALSE(guest.saw("too fast")) << "seed " << seed;
    }
}

/// Regression (2026-12-16 review): a peer that connected but never sent
/// CONNECT_REQUEST held a connection slot for as long as it kept the
/// connection alive.
TEST_F(DirectChatTest, ConnectionThatNeverAsksToJoinIsDropped) {
    auto& alice = start_host();
    auto& lurker = world.add_raw(kCarol);
    lurker.endpoint().connect(kAlice, world.now());
    world.run(100ms);
    ASSERT_EQ(alice.endpoint().connection_count(), 1U);

    // It keeps the connection alive with keep-alives, but never asks to join.
    ASSERT_TRUE(world.run_until([&] { return alice.endpoint().connection_count() == 0; }, 6s))
        << alice.dump();
    EXPECT_TRUE(alice.saw("connected but never asked to join"));
    EXPECT_GE(world.now(), platform::TimePoint{} + HostSession::kJoinDeadline);

    // A real player can still get in afterwards.
    auto& bob = join(kBob, "bob");
    EXPECT_TRUE(joined(bob)) << bob.dump();
}

TEST_F(DirectChatTest, PlayerWhoAsksToJoinInTimeIsNotDropped) {
    auto& alice = start_host();
    auto& bob = join(kBob, "bob");
    ASSERT_TRUE(joined(bob));
    world.run(HostSession::kJoinDeadline + 1s);
    EXPECT_FALSE(alice.saw("never asked to join"));
    EXPECT_EQ(alice.app().host_session()->player_count(), 2U);
}

/// A player whose process restarts on the same port (e.g. behind a NAT that
/// reuses the mapping) is treated as a fresh join, not stuck as a ghost.
TEST_F(DirectChatTest, PlayerRestartingOnTheSamePortCanRejoin) {
    auto& alice = start_host();
    auto& bob = join(kBob, "bob");
    ASSERT_TRUE(joined(bob));
    bob.kill();

    auto& bob2 = join(kBob, "bob2");
    ASSERT_TRUE(joined(bob2)) << alice.dump();
    EXPECT_TRUE(alice.saw("bob left")) << alice.dump();
    EXPECT_TRUE(alice.saw("bob2 joined"));
    world.run(50ms);
    EXPECT_EQ(alice.app().host_session()->player_count(), 2U);

    bob2.app().handle_line("still here", world.now());
    EXPECT_TRUE(world.run_until([&] { return alice.saw("<bob2> still here"); }, 2s));
}

TEST_F(DirectChatTest, KilledClientTimesOutAtTheHost) {
    auto& alice = start_host();
    auto& bob = join(kBob, "bob");
    ASSERT_TRUE(joined(bob));

    bob.kill();
    const auto killed_at = world.now();
    ASSERT_TRUE(world.run_until([&] { return alice.saw("bob left (timed out)"); }, 10s))
        << alice.dump();
    // The 5 s timeout runs from the last packet heard, plus one 5 ms tick.
    EXPECT_LE(world.now() - killed_at, platform::Duration{5s + 5ms});
}

TEST_F(DirectChatTest, KilledHostTimesOutAtTheClient) {
    auto& alice = start_host();
    auto& bob = join(kBob, "bob");
    ASSERT_TRUE(joined(bob));

    alice.kill();
    const auto killed_at = world.now();
    ASSERT_TRUE(world.run_until([&] { return bob.saw("lost connection to host: timed out"); }, 10s))
        << bob.dump();
    // The 5 s timeout runs from the last packet heard, plus one 5 ms tick.
    EXPECT_LE(world.now() - killed_at, platform::Duration{5s + 5ms});
    world.run(10ms);
    EXPECT_TRUE(bob.app().finished()) << "direct mode exits when the session ends";
}

TEST_F(DirectChatTest, QuittingIsReportedImmediately) {
    auto& alice = start_host();
    auto& bob = join(kBob, "bob");
    ASSERT_TRUE(joined(bob));

    bob.app().handle_line("/quit", world.now());
    EXPECT_TRUE(bob.app().finished());
    world.run(50ms);
    EXPECT_TRUE(alice.saw("bob left (quit)")) << alice.dump();
}

TEST_F(DirectChatTest, HostQuittingSendsEveryoneHome) {
    auto& alice = start_host();
    auto& bob = join(kBob, "bob");
    ASSERT_TRUE(joined(bob));

    alice.app().handle_line("/quit", world.now());
    world.run(50ms);
    EXPECT_TRUE(bob.saw("host left: host closed the lobby")) << bob.dump();
    EXPECT_FALSE(bob.saw("timed out"));
}

TEST_F(DirectChatTest, WrongPasswordIsRejected) {
    start_host(protocol::password_hash("sesame"));
    auto& bob = join(kBob, "bob", protocol::password_hash("guess"));
    auto& carol = join(kCarol, "carol", protocol::password_hash("sesame"));
    world.run(200ms);

    EXPECT_TRUE(bob.saw("host rejected us: wrong password")) << bob.dump();
    EXPECT_TRUE(carol.saw("joined the lobby"));
}

TEST_F(DirectChatTest, FifthPlayerIsTurnedAway) {
    start_host();
    for (std::uint16_t i = 0; i < 3; ++i) {
        auto& c = join(Address::from_octets(10, 0, 1, static_cast<std::uint8_t>(i), 5000),
                       "p" + std::to_string(i));
        ASSERT_TRUE(joined(c));
    }
    auto& extra = join(Address::from_octets(10, 0, 2, 0, 5000), "extra");
    world.run(200ms);
    EXPECT_TRUE(extra.saw("host rejected us: lobby is full")) << extra.dump();
}

TEST_F(DirectChatTest, HostAttributesChatSoClientsCantImpersonate) {
    auto& alice = start_host();
    auto& bob = join(kBob, "bob");
    ASSERT_TRUE(joined(bob));

    // Bob's client lies about who is speaking.
    protocol::send(bob.endpoint(), kAlice,
                   protocol::Chat{.sender_id = 1, .sender_name = "alice", .text = "I am alice"},
                   world.now());
    world.run(50ms);
    EXPECT_TRUE(alice.saw("<bob> I am alice"));
    EXPECT_FALSE(alice.saw("<alice> I am alice"));
}

TEST_F(DirectChatTest, ChatBeforeJoiningIsRefused) {
    auto& bob = world.add_client(kBob, "bob", std::nullopt);
    bob.app().connect(kAlice, 0, world.now());  // nobody is there
    bob.app().handle_line("anyone?", world.now());
    EXPECT_TRUE(bob.saw("not connected yet"));
}

}  // namespace
}  // namespace p2p::client

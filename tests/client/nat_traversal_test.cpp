// Phase 5: players behind simulated home routers find each other through
// the matchmaker, punch a hole when the NATs allow it, and fall back to the
// relay when they don't. Everything runs in-process on the NAT model in
// support/memory_network.hpp, so these are the CI stand-in for the manual
// cross-network test.

#include <gtest/gtest.h>

#include <cstdint>
#include <optional>
#include <span>
#include <utility>

#include "protocol/messages.hpp"
#include "support/world.hpp"
#include "transport/types.hpp"
#include "wire/header.hpp"

namespace p2p::client {
namespace {

using namespace std::chrono_literals;
using platform::Address;
using test::ClientNode;
using test::NatType;

constexpr Address kMatchmaker = Address::from_octets(203, 0, 113, 100, 9000);

// Two homes, each behind its own router.
constexpr std::uint32_t kHomeA = Address::from_octets(203, 0, 113, 10, 0).ip();
constexpr std::uint32_t kHomeB = Address::from_octets(198, 51, 100, 20, 0).ip();
constexpr Address kAlice = Address::from_octets(192, 168, 1, 10, 7777);  // LAN of home A
constexpr Address kBob = Address::from_octets(10, 0, 0, 5, 50001);       // LAN of home B
constexpr Address kAlicesFlatmate = Address::from_octets(192, 168, 1, 11, 50002);

constexpr auto kIntroduce = std::to_underlying(protocol::MessageType::Introduce);
constexpr auto kHello = std::to_underlying(transport::ControlType::Hello);
constexpr auto kPunch = std::to_underlying(protocol::MessageType::Punch);

/// The type byte of one of our packets (after the 2-byte magic).
std::optional<std::uint8_t> packet_type(std::span<const std::byte> data) {
    if (data.size() < wire::kHeaderSize) {
        return std::nullopt;
    }
    return std::to_integer<std::uint8_t>(data[2]);
}

class NatTraversalTest : public ::testing::Test {
  protected:
    NatTraversalTest() : mm{world.add_matchmaker(kMatchmaker)} {}

    void behind(const Address& host, std::uint32_t router_ip, NatType type) {
        const auto it = routers.find(router_ip);
        const auto nat = it != routers.end() ? it->second : world.net.add_nat(router_ip, type);
        routers[router_ip] = nat;
        world.net.put_behind_nat(host, nat);
    }

    ClientNode& player(Address address, std::string name, bool no_punch = false) {
        return world.add_client(address, std::move(name), kMatchmaker, std::nullopt, no_punch);
    }

    void say(ClientNode& c, std::string_view line) { c.app().handle_line(line, world.now()); }

    bool wait_for(const ClientNode& c, std::string_view text, platform::Duration limit = 8s) {
        return world.run_until([&] { return c.saw(text); }, limit);
    }

    /// alice hosts "friday"; `joiner` joins it. Returns once joined.
    void host_and_join(ClientNode& alice, ClientNode& joiner) {
        say(alice, "/create friday");
        ASSERT_TRUE(wait_for(alice, "is listed")) << alice.dump();
        say(joiner, "/join friday");
        ASSERT_TRUE(wait_for(joiner, "joined the lobby")) << joiner.dump() << "--- host:\n"
                                                          << alice.dump();
    }

    void chat_both_ways(ClientNode& alice, ClientNode& bob) {
        say(bob, "hello from bob");
        EXPECT_TRUE(wait_for(alice, "<bob> hello from bob", 3s)) << alice.dump();
        say(alice, "hi bob");
        EXPECT_TRUE(wait_for(bob, "<alice> hi bob", 3s)) << bob.dump();
    }

    test::World world;
    test::MatchmakerNode& mm;
    std::map<std::uint32_t, std::size_t> routers;
};

// --- the NAT model itself ------------------------------------------------------

TEST_F(NatTraversalTest, ModelDropsUnsolicitedPacketsAtARouter) {
    behind(kAlice, kHomeA, NatType::PortRestrictedCone);
    auto& alice = player(kAlice, "alice");
    say(alice, "/create friday");
    ASSERT_TRUE(wait_for(alice, "is listed"));

    // The matchmaker saw alice's router address, not her LAN address...
    const auto* lobby = mm.server().lobbies().list("", 0, 16).lobbies.at(0);
    EXPECT_EQ(lobby->host_public.ip(), kHomeA);
    EXPECT_EQ(lobby->host_private, kAlice);  // ...and she reported her real LAN address

    // ...and a stranger who just sends to that address is filtered out.
    auto& mallory = world.add_raw(Address::from_octets(192, 0, 2, 66, 4444));
    mallory.endpoint().connect(lobby->host_public, world.now());
    world.run(1s);
    EXPECT_EQ(alice.endpoint().connection_count(), 0U);
    EXPECT_GT(world.net.nat_stats().filtered, 0U);
}

// --- punching ------------------------------------------------------------------

/// The Phase 5 exit criterion, simulated: two home networks, no port
/// forwarding, a direct connection.
TEST_F(NatTraversalTest, TwoConeNatsPunchThroughDirectly) {
    behind(kAlice, kHomeA, NatType::PortRestrictedCone);
    behind(kBob, kHomeB, NatType::PortRestrictedCone);
    auto& alice = player(kAlice, "alice");
    auto& bob = player(kBob, "bob");
    host_and_join(alice, bob);

    EXPECT_TRUE(bob.saw("hole punched: connecting directly")) << bob.dump();
    EXPECT_FALSE(bob.saw("relaying"));
    chat_both_ways(alice, bob);
    EXPECT_EQ(mm.server().stats().relayed, 0U);

    say(bob, "/who");
    EXPECT_TRUE(bob.saw("connection to host: direct"));
    say(alice, "/who");
    EXPECT_TRUE(alice.saw("bob [direct]")) << alice.dump();
}

TEST_F(NatTraversalTest, HostOnThePublicInternetIsReachedDirectly) {
    constexpr Address kServerHost = Address::from_octets(203, 0, 113, 50, 7777);
    behind(kBob, kHomeB, NatType::PortRestrictedCone);
    auto& alice = player(kServerHost, "alice");
    auto& bob = player(kBob, "bob");
    host_and_join(alice, bob);
    EXPECT_TRUE(bob.saw("hole punched: connecting directly to " + kServerHost.to_string()));
    chat_both_ways(alice, bob);
}

/// Regression for the private-candidate fix: two players in the same flat.
/// The router can't hairpin, so only the LAN address works.
TEST_F(NatTraversalTest, SameLanConnectsThroughThePrivateAddress) {
    behind(kAlice, kHomeA, NatType::PortRestrictedCone);
    behind(kAlicesFlatmate, kHomeA, NatType::PortRestrictedCone);
    auto& alice = player(kAlice, "alice");
    auto& bob = player(kAlicesFlatmate, "bob");
    host_and_join(alice, bob);

    EXPECT_TRUE(bob.saw("hole punched: connecting directly to " + kAlice.to_string()))
        << bob.dump();
    EXPECT_GT(world.net.nat_stats().unroutable, 0U) << "the hairpin path should have failed";
    chat_both_ways(alice, bob);
    EXPECT_EQ(mm.server().stats().relayed, 0U);
}

/// The matchmaker's INTRODUCE to the host is the one packet nobody retries.
/// Without it the host never probes, so its router drops the joiner's
/// probes. Losing the first copy must not cost the direct path.
TEST_F(NatTraversalTest, LosingTheHostsIntroductionStillPunchesDirectly) {
    behind(kAlice, kHomeA, NatType::PortRestrictedCone);
    behind(kBob, kHomeB, NatType::PortRestrictedCone);
    auto& alice = player(kAlice, "alice");
    auto& bob = player(kBob, "bob");

    int lost = 0;
    world.net.set_drop([&](const Address& from, const Address& to, auto data) {
        if (from == kMatchmaker && to.ip() == kHomeA && packet_type(data) == kIntroduce &&
            lost == 0) {
            ++lost;
            return true;
        }
        return false;
    });
    host_and_join(alice, bob);

    EXPECT_EQ(lost, 1);
    EXPECT_TRUE(bob.saw("hole punched: connecting directly")) << bob.dump();
    EXPECT_FALSE(bob.saw("relaying")) << bob.dump();
    EXPECT_EQ(alice.count("is joining via the matchmaker"), 1U)
        << "the repeated introductions are one join\n"
        << alice.dump();
    chat_both_ways(alice, bob);
    EXPECT_EQ(mm.server().stats().relayed, 0U);
}

/// Bob's router lets anyone in but gives every destination its own port.
/// Alice's probes reach him, yet his answers leave from a port her router
/// has never seen. Her probes alone must not count as a working path.
TEST_F(NatTraversalTest, OneWayPathIsNotMistakenForAPunchedHole) {
    behind(kAlice, kHomeA, NatType::PortRestrictedCone);
    behind(kBob, kHomeB, NatType::SymmetricOpenFiltering);
    auto& alice = player(kAlice, "alice");
    auto& bob = player(kBob, "bob");

    say(alice, "/create friday");
    ASSERT_TRUE(wait_for(alice, "is listed"));
    const auto join_started = world.now();
    say(bob, "/join friday");
    ASSERT_TRUE(wait_for(bob, "joined the lobby")) << bob.dump() << "--- host:\n" << alice.dump();
    // The punch's 3 s, then the relay: not the 5 s connect timeout on top.
    EXPECT_LT(world.now() - join_started, platform::Duration{4s});

    EXPECT_FALSE(bob.saw("hole punched")) << bob.dump();
    EXPECT_TRUE(bob.saw("hole punching failed; relaying through the matchmaker")) << bob.dump();
    chat_both_ways(alice, bob);
    EXPECT_GT(mm.server().stats().relayed, 0U);
}

/// The punch works both ways, but the connection itself doesn't get
/// through on that path. The join falls back to the relay instead of
/// sending bob back to the browser.
TEST_F(NatTraversalTest, DirectConnectFailureFallsBackToTheRelay) {
    behind(kAlice, kHomeA, NatType::PortRestrictedCone);
    behind(kBob, kHomeB, NatType::PortRestrictedCone);
    auto& alice = player(kAlice, "alice");
    auto& bob = player(kBob, "bob");

    // Lose bob's Hellos on the direct path only (relayed ones go to the
    // matchmaker, wrapped).
    world.net.set_drop([&](const Address& from, const Address& to, auto data) {
        return from == kBob && to != kMatchmaker && packet_type(data) == kHello;
    });
    say(alice, "/create friday");
    ASSERT_TRUE(wait_for(alice, "is listed"));
    say(bob, "/join friday");
    ASSERT_TRUE(wait_for(bob, "joined the lobby", 12s)) << bob.dump() << "--- host:\n"
                                                        << alice.dump();

    EXPECT_TRUE(bob.saw("hole punched: connecting directly")) << bob.dump();
    EXPECT_TRUE(bob.saw("could not connect directly after all; relaying through the matchmaker"))
        << bob.dump();
    EXPECT_FALSE(bob.saw("lost connection")) << bob.dump();
    EXPECT_GT(world.net.dropped(), 0U);
    chat_both_ways(alice, bob);
    say(bob, "/who");
    EXPECT_TRUE(bob.saw("connection to host: relayed")) << bob.dump();
}

/// Every copy of the host's introduction is lost, so the first punch fails
/// and bob is relayed. That cause passes: the next retry finds the direct
/// path and both sides stop relaying, without the session noticing.
TEST_F(NatTraversalTest, RelayedPlayerMovesToADirectPathOnRetry) {
    behind(kAlice, kHomeA, NatType::PortRestrictedCone);
    behind(kBob, kHomeB, NatType::PortRestrictedCone);
    auto& alice = player(kAlice, "alice");
    auto& bob = player(kBob, "bob");
    world.net.set_drop([&](const Address& from, const Address& to, auto data) {
        return from == kMatchmaker && to.ip() == kHomeA && packet_type(data) == kIntroduce;
    });
    host_and_join(alice, bob);
    ASSERT_TRUE(bob.saw("hole punching failed; relaying")) << bob.dump();
    world.net.set_drop({});

    ASSERT_TRUE(wait_for(bob, "found a direct path to the host; no longer relaying", 40s))
        << bob.dump();
    ASSERT_TRUE(wait_for(alice, "no longer relaying", 5s)) << alice.dump();
    EXPECT_FALSE(bob.saw("lost connection")) << bob.dump();

    // Nothing goes through the matchmaker any more, in either direction.
    world.run(1s);
    const auto relayed = mm.server().stats().relayed;
    chat_both_ways(alice, bob);
    world.run(5s);
    EXPECT_EQ(mm.server().stats().relayed, relayed);
    say(bob, "/who");
    EXPECT_TRUE(bob.saw("connection to host: direct")) << bob.dump();
    say(alice, "/who");
    EXPECT_TRUE(alice.saw("bob [direct]")) << alice.dump();
}

/// Behind a symmetric NAT every retry fails. Bob gives up after a few,
/// and the relayed session carries on untouched.
TEST_F(NatTraversalTest, RetriesStopWhenNoDirectPathExists) {
    behind(kAlice, kHomeA, NatType::PortRestrictedCone);
    behind(kBob, kHomeB, NatType::Symmetric);
    auto& alice = player(kAlice, "alice");
    auto& bob = player(kBob, "bob");
    host_and_join(alice, bob);
    ASSERT_TRUE(bob.saw("relaying")) << bob.dump();

    std::vector<platform::TimePoint> probes;
    world.net.set_drop([&](const Address& from, const Address&, auto data) {
        if (from == kBob && packet_type(data) == kPunch) {
            probes.push_back(world.now());
        }
        return false;
    });
    world.run(400s, 20ms);

    // Bursts of probes (one per attempt), ending well before 400 s.
    int bursts = 0;
    for (std::size_t i = 0; i < probes.size(); ++i) {
        if (i == 0 || probes[i] - probes[i - 1] > 5s) {
            ++bursts;
        }
    }
    EXPECT_EQ(bursts, 3);
    ASSERT_FALSE(probes.empty());
    EXPECT_LT(probes.back() - probes.front(), platform::Duration{200s});

    EXPECT_FALSE(bob.saw("no longer relaying"));
    EXPECT_FALSE(bob.saw("lost connection")) << bob.dump();
    say(bob, "/who");
    EXPECT_TRUE(bob.saw("connection to host: relayed"));
    chat_both_ways(alice, bob);
}

// --- relay fallback ------------------------------------------------------------

TEST_F(NatTraversalTest, SymmetricNatFallsBackToTheRelay) {
    behind(kAlice, kHomeA, NatType::PortRestrictedCone);
    behind(kBob, kHomeB, NatType::Symmetric);  // e.g. a phone hotspot
    auto& alice = player(kAlice, "alice");
    auto& bob = player(kBob, "bob");

    say(alice, "/create friday");
    ASSERT_TRUE(wait_for(alice, "is listed"));
    const auto join_started = world.now();
    say(bob, "/join friday");
    ASSERT_TRUE(wait_for(bob, "joined the lobby")) << bob.dump() << "--- host:\n" << alice.dump();
    // Punching gets its 3 s, then the relay connects quickly.
    EXPECT_LT(world.now() - join_started, platform::Duration{4s});

    EXPECT_TRUE(bob.saw("hole punching failed; relaying through the matchmaker")) << bob.dump();
    chat_both_ways(alice, bob);
    EXPECT_GT(mm.server().stats().relayed, 0U);

    say(bob, "/who");
    EXPECT_TRUE(bob.saw("connection to host: relayed"));
    say(alice, "/who");
    EXPECT_TRUE(alice.saw("bob [relayed]")) << alice.dump();
}

TEST_F(NatTraversalTest, BothSymmetricStillConnectThroughTheRelay) {
    behind(kAlice, kHomeA, NatType::Symmetric);
    behind(kBob, kHomeB, NatType::Symmetric);
    auto& alice = player(kAlice, "alice");
    auto& bob = player(kBob, "bob");
    host_and_join(alice, bob);
    EXPECT_TRUE(bob.saw("relaying through the matchmaker"));
    chat_both_ways(alice, bob);
}

TEST_F(NatTraversalTest, NoPunchFlagForcesTheRelay) {
    behind(kAlice, kHomeA, NatType::PortRestrictedCone);
    behind(kBob, kHomeB, NatType::PortRestrictedCone);
    auto& alice = player(kAlice, "alice");
    auto& bob = player(kBob, "bob", /*no_punch=*/true);
    host_and_join(alice, bob);
    EXPECT_TRUE(bob.saw("relaying through the matchmaker (--no-punch)"));
    EXPECT_FALSE(bob.saw("hole punched"));
    chat_both_ways(alice, bob);
    EXPECT_GT(mm.server().stats().relayed, 0U);
}

TEST_F(NatTraversalTest, RelayedSessionStaysUpWhileIdle) {
    behind(kAlice, kHomeA, NatType::PortRestrictedCone);
    behind(kBob, kHomeB, NatType::Symmetric);
    auto& alice = player(kAlice, "alice");
    auto& bob = player(kBob, "bob");
    host_and_join(alice, bob);

    // Well past the 5 s timeout and the relay's 30 s idle expiry:
    // keep-alives keep both the connection and the relay pair alive.
    world.run(40s, 20ms);
    EXPECT_FALSE(alice.saw("bob left")) << alice.dump();
    EXPECT_FALSE(bob.saw("lost connection")) << bob.dump();
    chat_both_ways(alice, bob);
}

TEST_F(NatTraversalTest, KilledRelayedPlayerTimesOutAtTheHost) {
    behind(kAlice, kHomeA, NatType::PortRestrictedCone);
    behind(kBob, kHomeB, NatType::Symmetric);
    auto& alice = player(kAlice, "alice");
    auto& bob = player(kBob, "bob");
    host_and_join(alice, bob);
    bob.kill();
    EXPECT_TRUE(wait_for(alice, "bob left (timed out)", 7s)) << alice.dump();
}

TEST_F(NatTraversalTest, LeavingDuringPunchingCancelsCleanly) {
    behind(kAlice, kHomeA, NatType::PortRestrictedCone);
    behind(kBob, kHomeB, NatType::Symmetric);
    auto& alice = player(kAlice, "alice");
    auto& bob = player(kBob, "bob");
    say(alice, "/create friday");
    ASSERT_TRUE(wait_for(alice, "is listed"));
    say(bob, "/join friday");
    ASSERT_TRUE(wait_for(bob, "punching through"));
    EXPECT_EQ(bob.app().state(), App::State::Punching);
    say(bob, "/leave");
    EXPECT_EQ(bob.app().state(), App::State::Idle);
    world.run(5s);
    EXPECT_EQ(bob.app().state(), App::State::Idle) << bob.dump();
    EXPECT_FALSE(bob.saw("relaying")) << "the abandoned punch must not fall back to the relay";
    EXPECT_EQ(alice.app().host_session()->player_count(), 1U);
}

}  // namespace
}  // namespace p2p::client

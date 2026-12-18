// Phase 6: the host simulates, everyone sees the same room. Four players on
// a simulated bad network, with a fake clock.

#include <gtest/gtest.h>

#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <iostream>

#include "game/world.hpp"
#include "protocol/send.hpp"
#include "support/world.hpp"
#include "wire/header.hpp"

namespace p2p::client {
namespace {

using namespace std::chrono_literals;
using platform::Address;
using test::ClientNode;

constexpr Address kAlice = Address::from_octets(10, 0, 0, 1, 7777);
constexpr Address kBob = Address::from_octets(10, 0, 0, 2, 50001);
constexpr Address kCarol = Address::from_octets(10, 0, 0, 3, 50002);
constexpr Address kDave = Address::from_octets(10, 0, 0, 4, 50003);

/// SYNC_SEED overrides the NetSim seed, to check the result isn't luck.
std::uint32_t seed() {
    const char* s = std::getenv("SYNC_SEED");
    return s != nullptr ? static_cast<std::uint32_t>(std::strtoul(s, nullptr, 10)) : 7U;
}

const RoomPlayer* find(const RoomView& view, std::string_view name) {
    const auto it = std::ranges::find(view, name, &RoomPlayer::name);
    return it == view.end() ? nullptr : &*it;
}

class StateSyncTest : public ::testing::Test {
  protected:
    void start(std::optional<transport::NetSimConfig> network = std::nullopt) {
        sim = network;
        alice = &world.add_client(kAlice, "alice", std::nullopt, sim);
        alice->app().host(0, world.now());
        for (auto [addr, name] : {std::pair{kBob, "bob"}, {kCarol, "carol"}, {kDave, "dave"}}) {
            auto& c = world.add_client(addr, name, std::nullopt, sim);
            c.app().connect(kAlice, 0, world.now());
            players.push_back(&c);
        }
        // Joined, and knows everyone's name: on a lossy link the roster
        // (reliable) can trail the first snapshots (unreliable) by a few
        // resends.
        for (auto* c : players) {
            ASSERT_TRUE(world.run_until(
                [&] {
                    const auto* s = c->app().client_session();
                    return s != nullptr && s->player_names().size() == 4;
                },
                15s))
                << c->dump();
        }
        bob = players[0];
        carol = players[1];

        // Squares stay put until the game starts (Phase 7): ready up, start.
        for (auto* c : players) {
            c->app().handle_line("/ready", world.now());
        }
        ASSERT_TRUE(world.run_until([&] { return alice->app().lobby()->all_ready(); }, 15s));
        alice->app().handle_line("/start", world.now());
        for (auto* c : players) {
            ASSERT_TRUE(world.run_until(
                [&] {
                    const auto* l = c->app().lobby();
                    return l != nullptr && l->playing();
                },
                15s))
                << c->dump();
        }
    }

    void move(ClientNode& c, std::string_view dirs) {
        c.app().handle_line("/move " + std::string{dirs}, world.now());
    }

    /// The host's (true) position of `name`.
    const RoomPlayer& truth(std::string_view name) {
        host_view = alice->app().room_view(world.now());
        const auto* p = find(host_view, name);
        EXPECT_NE(p, nullptr) << name;
        return *p;
    }

    test::World world;
    std::optional<transport::NetSimConfig> sim;
    ClientNode* alice = nullptr;
    ClientNode* bob = nullptr;
    ClientNode* carol = nullptr;
    std::vector<ClientNode*> players;
    RoomView host_view;
};

TEST_F(StateSyncTest, EveryoneSeesAllFourSquares) {
    start();
    world.run(500ms);
    for (auto* c : players) {
        const auto view = c->app().room_view(world.now());
        EXPECT_EQ(view.size(), 4U) << c->dump();
        EXPECT_EQ(std::ranges::count_if(view, &RoomPlayer::is_me), 1);
        EXPECT_EQ(std::ranges::count_if(view, &RoomPlayer::is_host), 1);
    }
}

TEST_F(StateSyncTest, ClientInputMovesOnlyItsOwnSquareOnTheHost) {
    start();
    const float bob_x = truth("bob").x;
    const float carol_x = truth("carol").x;
    move(*bob, "l");
    world.run(1s);
    EXPECT_LT(truth("bob").x, bob_x - 100.0F);
    EXPECT_FLOAT_EQ(truth("carol").x, carol_x);
    move(*bob, "stop");
}

TEST_F(StateSyncTest, HostMovesToo) {
    start();
    const float y = truth("alice").y;
    alice->app().handle_line("/move d", world.now());
    world.run(500ms);
    EXPECT_GT(truth("alice").y, y + 50.0F);
}

TEST_F(StateSyncTest, ClientsConvergeOnTheHostsPositions) {
    start();
    move(*bob, "ul");
    world.run(1s);
    move(*bob, "stop");
    world.run(1s);  // let the last snapshots arrive and interpolation settle

    const auto& real = truth("bob");
    for (auto* c : players) {
        const auto view = c->app().room_view(world.now());
        const auto* seen = find(view, "bob");
        ASSERT_NE(seen, nullptr);
        EXPECT_NEAR(seen->x, real.x, 0.1F) << c->dump();
        EXPECT_NEAR(seen->y, real.y, 0.1F);
    }
}

/// The Phase 6 exit criterion, simulated: four players move smoothly with
/// --simulate-lag 120 --simulate-loss 10.
TEST_F(StateSyncTest, MovementIsSmoothOnABadNetwork) {
    start(transport::NetSimConfig{.loss = 0.10, .latency = 120ms, .jitter = 0ms, .seed = seed()});
    // Join order under loss decides spawn corners, so send bob towards
    // whichever side of the room has more space.
    const float dir = truth("bob").x > game::kRoomWidth / 2 ? -1.0F : 1.0F;
    for (auto* c : players) {
        move(*c, c == bob ? (dir < 0 ? "l" : "r") : "u");
    }
    world.run(1s);  // warm up: inputs reach the host, snapshots flow back

    // Carol watches bob cross the room at ~60 fps for 2 s.
    const float per_frame = game::kSpeed * 0.016F;
    std::optional<float> last_x;
    int frames = 0;
    int frozen = 0;
    int hitches = 0;  ///< Frames that caught up more than 2 frames' worth.
    for (int i = 0; i < 125; ++i) {
        world.run(16ms, 4ms);
        const auto view = carol->app().room_view(world.now());
        const auto* b = find(view, "bob");
        ASSERT_NE(b, nullptr) << carol->dump();
        if (b->x <= 1.0F || b->x >= game::kRoomWidth - game::kSquareSize - 1.0F) {
            break;  // reached a wall
        }
        if (last_x) {
            const float moved = (b->x - *last_x) * dir;
            EXPECT_GE(moved, -0.01F) << "bob moved backwards on carol's screen";
            hitches += moved > 2.0F * per_frame ? 1 : 0;
            frozen += moved == 0.0F ? 1 : 0;
        }
        last_x = b->x;
        ++frames;
    }
    EXPECT_GT(frames, 60);
    // Every node here simulates 10% loss, so a snapshot crosses two lossy
    // hops (~19% loss). The 150 ms buffer bridges two lost snapshots in a
    // row; three in a row (~0.7% of snapshots) still shows as one short
    // hitch. Measured over 40 seeds: about one hitch per 8 s of movement.
    // Allow one in this 2 s window, and no sustained stalling.
    EXPECT_LE(hitches, 1) << "visible jumps";
    EXPECT_LE(frozen, frames / 10) << "visible stalls";
}

/// The bandwidth budget in PLANNING.md (Phase 6), measured: four players,
/// all moving, for 10 s on a clean network.
/// Client-side prediction: on a 120 ms each-way link, our own square moves
/// on the next frame, while others see it a round trip plus the
/// interpolation delay later. Once we stop, everyone agrees.
TEST_F(StateSyncTest, OwnSquareRespondsAtOnceAndAgreesWithTheHostAfterwards) {
    start(transport::NetSimConfig{.loss = 0.10, .latency = 120ms, .jitter = 10ms, .seed = seed()});
    world.run(500ms);
    const auto me = [&] { return *find(bob->app().room_view(world.now()), "bob"); };
    const float x0 = me().x;
    const float dir = x0 > game::kRoomWidth / 2 ? -1.0F : 1.0F;
    move(*bob, dir < 0 ? "l" : "r");
    world.run(20ms, 4ms);
    EXPECT_GT((me().x - x0) * dir, 1.0F) << "moved within one frame";
    EXPECT_FLOAT_EQ(find(carol->app().room_view(world.now()), "bob")->x, x0)
        << "carol can't know yet";

    // Steady motion: drawn smoothly, never pulled back by trailing snapshots.
    float last = me().x;
    for (int i = 0; i < 40; ++i) {
        world.run(16ms, 4ms);
        const float x = me().x;
        EXPECT_GT((x - last) * dir, 0.0F) << "frame " << i;
        last = x;
    }
    move(*bob, "stop");
    world.run(1500ms);

    const auto& real = truth("bob");
    EXPECT_NEAR(me().x, real.x, 0.1F) << "settled onto the host's position";
    EXPECT_NEAR(me().y, real.y, 0.1F);
    const auto& pred = bob->app().client_session()->predictor();
    EXPECT_EQ(pred.snaps(), 0U) << "drift is corrected smoothly, never snapped";
}

TEST_F(StateSyncTest, PredictionFollowsAResetToTheSpawnPoint) {
    start();
    move(*bob, "d");
    world.run(500ms);
    move(*bob, "stop");
    alice->app().handle_line("/reset", world.now());
    world.run(1s);
    const auto me = *find(bob->app().room_view(world.now()), "bob");
    EXPECT_NEAR(me.x, truth("bob").x, 0.1F);
    EXPECT_NEAR(me.y, truth("bob").y, 0.1F);
}

TEST_F(StateSyncTest, BandwidthStaysWithinBudget) {
    start();
    for (auto* c : players) {
        move(*c, "u");
    }
    alice->app().handle_line("/move d", world.now());
    const auto before = alice->endpoint().connection(kBob)->stats();
    world.run(10s);
    const auto after = alice->endpoint().connection(kBob)->stats();

    constexpr double kSeconds = 10.0;
    constexpr double kIpUdp = 28.0;  // IPv4 + UDP headers per packet
    const auto rate = [&](std::uint64_t bytes, std::uint64_t packets) {
        return (static_cast<double>(bytes) + kIpUdp * static_cast<double>(packets)) / kSeconds;
    };
    const double down_pps =
        static_cast<double>(after.packets_sent - before.packets_sent) / kSeconds;
    const double up_pps =
        static_cast<double>(after.packets_received - before.packets_received) / kSeconds;
    const double down =
        rate(after.bytes_sent - before.bytes_sent, after.packets_sent - before.packets_sent);
    const double up = rate(after.bytes_received - before.bytes_received,
                           after.packets_received - before.packets_received);
    RecordProperty("host_to_client_bytes_per_s", std::to_string(static_cast<int>(down)));
    RecordProperty("client_to_host_bytes_per_s", std::to_string(static_cast<int>(up)));
    std::cout << "budget: host->client " << down << " B/s (" << down_pps << " pkt/s), client->host "
              << up << " B/s (" << up_pps << " pkt/s)\n";

    // 20 snapshots/s; inputs every 50 ms. Allow some keepalives/acks.
    EXPECT_NEAR(down_pps, 20.0, 2.0);
    EXPECT_LE(up_pps, 22.0);
    EXPECT_LT(down, 1600.0);  // < 1.6 KB/s per client
    EXPECT_LT(up, 1200.0);
    // Through the relay, a 4-player lobby's host sends 3 * 20 = 60 pkt/s:
    // well inside the matchmaker's 300 pkt/s per-IP relay budget.
    EXPECT_LT(3.0 * down_pps, 300.0);
}

/// A key press whose INPUT packet is lost reaches the host through the
/// change repeats (~15 ms later), not the next regular send (50 ms).
TEST_F(StateSyncTest, ALostKeyPressIsRepeatedQuickly) {
    start();
    world.run(200ms);  // settle into the regular 50 ms rhythm
    bool armed = true;
    world.net.set_drop([&](const Address& from, const Address&, auto data) {
        const bool input =
            data.size() > wire::kHeaderSize &&
            std::to_integer<std::uint8_t>(data[2]) ==
                std::to_underlying(protocol::MessageType::PlayerInput) &&
            std::to_integer<std::uint8_t>(data[wire::kHeaderSize]) == protocol::button::kLeft;
        if (armed && from == kBob && input) {
            armed = false;  // lose only the first packet with the press
            return true;
        }
        return false;
    });

    const float x = truth("bob").x;
    const auto pressed = world.now();
    bob->app().set_buttons(protocol::button::kLeft, world.now());
    ASSERT_TRUE(world.run_until([&] { return truth("bob").x < x; }, 1s));
    EXPECT_FALSE(armed) << "the first press packet should have been dropped";
    // Repeat after 15 ms, then at most one 16.7 ms simulation tick.
    EXPECT_LE(world.now() - pressed, platform::Duration{35ms});
}

TEST_F(StateSyncTest, AppDeadlinesCoverTheSimulationAndInputs) {
    start();
    world.run(100ms);
    const auto now = world.now();
    EXPECT_LE(alice->app().next_deadline(), now + game::kTickDuration)
        << "the host must wake for every simulation step";
    EXPECT_LE(bob->app().next_deadline(), now + game::kInputInterval);
    bob->app().set_buttons(protocol::button::kUp, now);
    EXPECT_EQ(bob->app().next_deadline(), now + game::kInputRepeatGap);
}

TEST_F(StateSyncTest, InputWithUnknownButtonsIsIgnored) {
    start();
    const float x = truth("bob").x;
    const float y = truth("bob").y;
    // Hand-craft an INPUT with bits outside up/down/left/right.
    const std::array<std::byte, 1> bad{std::byte{0xF0}};
    bob->endpoint().send(kAlice, transport::Channel::Unreliable,
                         std::to_underlying(protocol::MessageType::PlayerInput), bad, world.now());
    world.run(500ms);
    EXPECT_FLOAT_EQ(truth("bob").x, x);
    EXPECT_FLOAT_EQ(truth("bob").y, y);
}

TEST_F(StateSyncTest, InputFromAPeerOutsideTheRoomIsIgnored) {
    start();
    // Eve completes the transport handshake but never asks to join.
    constexpr Address kEve = Address::from_octets(10, 0, 0, 9, 50009);
    auto& eve = world.add_raw(kEve);
    eve.endpoint().connect(kAlice, world.now());
    ASSERT_TRUE(world.run_until(
        [&] {
            return eve.endpoint().connection(kAlice) != nullptr &&
                   eve.endpoint().connection(kAlice)->state() ==
                       transport::ConnectionState::Connected;
        },
        2s));
    const auto before = alice->app().room_view(world.now());
    const std::array<std::byte, 1> left{std::byte{protocol::button::kLeft}};
    for (int i = 0; i < 10; ++i) {
        eve.endpoint().send(kAlice, transport::Channel::Unreliable,
                            std::to_underlying(protocol::MessageType::PlayerInput), left,
                            world.now());
        world.run(50ms);
    }
    const auto after = alice->app().room_view(world.now());
    ASSERT_EQ(after.size(), before.size());
    for (std::size_t i = 0; i < after.size(); ++i) {
        EXPECT_FLOAT_EQ(after[i].x, before[i].x) << after[i].name;
    }
}

TEST_F(StateSyncTest, LeavingRemovesTheSquare) {
    start();
    bob->app().handle_line("/leave", world.now());
    world.run(500ms);
    EXPECT_EQ(alice->app().room_view(world.now()).size(), 3U);
    const auto view = carol->app().room_view(world.now());
    EXPECT_EQ(view.size(), 3U);
    EXPECT_EQ(find(view, "bob"), nullptr);
}

TEST_F(StateSyncTest, WhereAndStatsCommands) {
    start();
    world.run(300ms);  // first snapshots
    bob->app().handle_line("/where", world.now());
    EXPECT_TRUE(bob->saw("bob (you) at "));
    EXPECT_TRUE(bob->saw("alice at "));
    bob->app().handle_line("/stats", world.now());
    EXPECT_TRUE(bob->saw("host (direct): rtt ")) << bob->dump();
    alice->app().handle_line("/stats", world.now());
    EXPECT_TRUE(alice->saw("carol (direct): rtt "));
    world.run(1500ms);  // a full bandwidth window
    bob->app().handle_line("/net", world.now());
    EXPECT_TRUE(bob->saw("host (direct): rtt ")) << bob->dump();
    EXPECT_TRUE(bob->saw("interpolation delay ")) << bob->dump();
    EXPECT_TRUE(bob->saw("prediction: 0 corrections, 0 snaps")) << bob->dump();
    const auto lines = alice->app().net_overlay();
    ASSERT_EQ(lines.size(), 3U) << "one per player; no client lines on the host";
    EXPECT_NE(lines[0].find("loss 0.0%"), std::string::npos) << lines[0];
    EXPECT_EQ(lines[0].find(" 0.0 up"), std::string::npos) << "snapshots flow: " << lines[0];
    bob->app().handle_line("/move x", world.now());
    EXPECT_TRUE(bob->saw("usage: /move"));
}

}  // namespace
}  // namespace p2p::client

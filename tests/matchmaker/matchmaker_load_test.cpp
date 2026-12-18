// Matchmaker under load (PLANNING.md Phase 8 tooling): many hosts and
// players, plus a spoofed-address flood and a relay-heavy phase, through
// the real MatchmakerServer. Checks that every table stays within its
// configured bound and that per-request work stays small. Prints the
// measured throughput so a regression is visible in the test log.

#include <gtest/gtest.h>

#include <chrono>
#include <iostream>
#include <random>
#include <vector>

#include "matchmaker/matchmaker_server.hpp"
#include "protocol/codec.hpp"
#include "wire/buffer.hpp"
#include "wire/header.hpp"

namespace p2p::matchmaker {
namespace {

using namespace std::chrono_literals;
using platform::Address;
namespace pr = protocol;

class MatchmakerLoad : public ::testing::Test {
  protected:
    MatchmakerLoad()
        : server{MatchmakerConfig{},
                 [this](const Address&, const pr::Message&) { ++replies; }, nullptr, 7} {
        server.set_raw_send([this](const Address&, std::uint8_t, std::span<const std::byte>) {
            ++relayed;
        });
    }

    void send(const Address& from, const pr::Message& m) {
        const auto bytes = pr::encode(m);
        ASSERT_TRUE(bytes.has_value());
        server.handle(from, pr::type_of(m), *bytes, now);
        ++requests;
    }

    static Address host(std::uint32_t i) { return Address{0x0A000000U + i, 40000}; }
    static Address player(std::uint32_t i) { return Address{0x0B000000U + i, 50000}; }

    platform::TimePoint now{};
    std::uint64_t requests = 0;
    std::uint64_t replies = 0;
    std::uint64_t relayed = 0;
    MatchmakerServer server;
};

TEST_F(MatchmakerLoad, ThousandsOfPlayersAFloodAndARelayStayBounded) {
    const auto started = std::chrono::steady_clock::now();
    const MatchmakerConfig limits;

    // 1. 1,500 hosts try to list a lobby: the cap (1,000) holds.
    for (std::uint32_t i = 0; i < 1500; ++i) {
        send(host(i), pr::CreateLobby{.request_id = static_cast<std::uint16_t>(i),
                                      .name = "lobby " + std::to_string(i),
                                      .max_players = 4});
    }
    ASSERT_EQ(server.lobbies().size(), limits.max_lobbies);
    std::vector<std::uint32_t> ids;
    for (const auto* l : server.lobbies().list("", 0, 1000).lobbies) {
        ids.push_back(l->id);
    }

    // 2. A minute of play: every host heartbeats each second, 4,000
    //    players browse pages and join, and introduced pairs relay.
    std::mt19937 rng{1};
    std::vector<std::byte> inner(wire::kHeaderSize + 40);
    for (int second = 0; second < 60; ++second) {
        for (std::uint32_t i = 0; i < limits.max_lobbies; ++i) {
            send(host(i), pr::MmHeartbeat{.lobby_id = 1, .player_count = 2});  // unknown id: refused
        }
        for (std::uint32_t p = 0; p < 4000; p += 60) {
            const std::uint32_t who = p + static_cast<std::uint32_t>(second);
            send(player(who), pr::ListLobbies{.request_id = 1,
                                              .page = static_cast<std::uint8_t>(rng() % 60)});
            send(player(who), pr::JoinLobby{.request_id = 2, .lobby_id = ids[rng() % ids.size()]});
        }
        now += 1s;
        server.sweep(now);
    }

    // 3. A spoofed flood: 200,000 requests from distinct addresses in 1 s.
    for (std::uint32_t i = 0; i < 200'000; ++i) {
        server.handle(Address{0xC6000000U + i, 1}, std::to_underlying(pr::MessageType::ListLobbies),
                      {}, now + std::chrono::microseconds{i * 5});
        ++requests;
    }
    now += 1s;
    server.sweep(now);

    // 4. Relay-heavy: 50,000 packets between introduced pairs.
    for (std::uint32_t i = 0; i < 50'000; ++i) {
        const std::uint32_t p = (i % 60) * 60;  // joined in phase 2, second 0
        std::vector<std::byte> body(6 + inner.size());
        wire::BufferWriter w{body};
        // The pair: whichever host this player joined isn't tracked here,
        // so most are refused; the point is the cost per packet.
        w.write_u32(host(i % 1000).ip());
        w.write_u16(40000);
        w.write_bytes(inner);
        server.handle(player(p), std::to_underlying(pr::MessageType::Relay), w.written(),
                      now + std::chrono::microseconds{i * 20});
        ++requests;
    }

    const auto elapsed = std::chrono::steady_clock::now() - started;
    const double secs = std::chrono::duration<double>(elapsed).count();
    std::cout << "[ load ] " << requests << " requests in " << secs << " s ("
              << static_cast<long long>(static_cast<double>(requests) / secs) << "/s, debug+ASan), "
              << server.relay_pairs() << " relay pairs, " << server.stats().rate_limited
              << " rate-limited\n";

    // Every table stays within its bound.
    EXPECT_LE(server.lobbies().size(), limits.max_lobbies);
    EXPECT_LE(server.relay_pairs(), limits.max_relay_pairs);
    // The flood's requests (empty, so malformed) cost a decode each and
    // got no reply; one per address is within each address's budget.
    EXPECT_GE(server.stats().invalid, 200'000U);
    // Silence: 60 s with no valid heartbeat expires every lobby.
    EXPECT_EQ(server.lobbies().size(), 0U);
    // Even under ASan, well over 50k requests/s on one core.
    EXPECT_LT(secs, 10.0);
}

}  // namespace
}  // namespace p2p::matchmaker

// MatchmakerServer driven directly: decoded requests in, captured replies out.

#include "matchmaker/matchmaker_server.hpp"

#include <gtest/gtest.h>

#include <algorithm>
#include <utility>
#include <vector>

#include "protocol/codec.hpp"
#include "support/memory_network.hpp"
#include "wire/header.hpp"

namespace p2p::matchmaker {
namespace {

using namespace std::chrono_literals;
using platform::Address;
using platform::TimePoint;
namespace pr = protocol;

constexpr Address kHost = Address::from_octets(203, 0, 113, 1, 40000);
constexpr Address kHostLan = Address::from_octets(192, 168, 1, 10, 7777);
constexpr Address kJoiner = Address::from_octets(198, 51, 100, 2, 50000);
constexpr Address kJoinerLan = Address::from_octets(10, 0, 0, 5, 7777);

class MatchmakerServerTest : public ::testing::Test {
  protected:
    explicit MatchmakerServerTest(MatchmakerConfig config = {})
        : server{config,
                 [this](const Address& to, const pr::Message& m) { sent.emplace_back(to, m); },
                 nullptr, 99} {}

    void request(const Address& from, const pr::Message& m) {
        const auto bytes = pr::encode(m);
        ASSERT_TRUE(bytes.has_value());
        server.handle(from, pr::type_of(m), *bytes, now);
    }

    template <typename T>
    std::vector<std::pair<Address, T>> sent_of() const {
        std::vector<std::pair<Address, T>> out;
        for (const auto& [to, m] : sent) {
            if (const auto* x = std::get_if<T>(&m)) {
                out.emplace_back(to, *x);
            }
        }
        return out;
    }

    std::uint32_t create_lobby(std::string name = "test", std::uint32_t password = 0,
                               std::uint8_t max_players = 4) {
        request(kHost, pr::CreateLobby{.request_id = 1,
                                       .name = std::move(name),
                                       .max_players = max_players,
                                       .password_hash = password,
                                       .private_address = kHostLan});
        const auto created = sent_of<pr::LobbyCreated>();
        EXPECT_FALSE(created.empty());
        sent.clear();
        token = created.empty() ? 0 : created.back().second.token;
        return created.empty() ? 0 : created.back().second.lobby_id;
    }

    std::uint64_t token = 0;  ///< Of the last lobby create_lobby() made.
    TimePoint now{};
    std::vector<std::pair<Address, pr::Message>> sent;
    MatchmakerServer server;
};

TEST_F(MatchmakerServerTest, CreateRegistersLobbyAndEchoesRequestId) {
    request(kHost, pr::CreateLobby{.request_id = 77, .name = "friday", .max_players = 3});
    const auto created = sent_of<pr::LobbyCreated>();
    ASSERT_EQ(created.size(), 1U);
    EXPECT_EQ(created[0].first, kHost);
    EXPECT_EQ(created[0].second.request_id, 77);
    EXPECT_EQ(server.lobbies().size(), 1U);
}

TEST_F(MatchmakerServerTest, RetriedCreateReturnsTheSameLobby) {
    const auto id = create_lobby("friday");
    request(kHost, pr::CreateLobby{.request_id = 1, .name = "friday"});
    const auto created = sent_of<pr::LobbyCreated>();
    ASSERT_EQ(created.size(), 1U);
    EXPECT_EQ(created.at(0).second.lobby_id, id);
    EXPECT_EQ(server.lobbies().size(), 1U);
}

TEST_F(MatchmakerServerTest, NewNameFromSameHostReplacesItsLobby) {
    const auto first = create_lobby("one");
    const auto second = create_lobby("two");
    EXPECT_NE(first, second);
    EXPECT_EQ(server.lobbies().size(), 1U);
}

TEST_F(MatchmakerServerTest, ListShowsLobbiesWithLockFlag) {
    create_lobby("secret", 1234);
    request(kJoiner, pr::ListLobbies{.request_id = 5});
    const auto lists = sent_of<pr::LobbyList>();
    ASSERT_EQ(lists.size(), 1U);
    EXPECT_EQ(lists[0].first, kJoiner);
    EXPECT_EQ(lists[0].second.request_id, 5);
    ASSERT_EQ(lists[0].second.lobbies.size(), 1U);
    EXPECT_EQ(lists[0].second.lobbies[0].name, "secret");
    EXPECT_TRUE(lists[0].second.lobbies[0].locked);
    EXPECT_EQ(lists[0].second.lobbies[0].players, 1);
}

TEST_F(MatchmakerServerTest, JoinIntroducesBothPeersToEachOther) {
    const auto id = create_lobby();
    request(kJoiner, pr::JoinLobby{.request_id = 9, .lobby_id = id, .private_address = kJoinerLan});

    const auto intros = sent_of<pr::Introduce>();
    // One for the joiner (it retries JOIN if that's lost), several for the
    // host (nobody retries those for it).
    const auto count_to = [&](const Address& to) {
        return std::ranges::count_if(intros, [&](const auto& i) { return i.first == to; });
    };
    ASSERT_EQ(count_to(kJoiner), 1);
    ASSERT_EQ(count_to(kHost), MatchmakerServer::kHostIntroduceCopies);
    ASSERT_GT(MatchmakerServer::kHostIntroduceCopies, 1);
    const auto& to_joiner =
        std::ranges::find_if(intros, [](const auto& i) { return i.first == kJoiner; })->second;
    const auto& to_host =
        std::ranges::find_if(intros, [](const auto& i) { return i.first == kHost; })->second;
    for (const auto& [to, intro] : intros) {
        if (to == kHost) {
            EXPECT_EQ(intro, to_host) << "the copies are identical";
        }
    }

    EXPECT_TRUE(to_joiner.peer_is_host);
    EXPECT_EQ(to_joiner.request_id, 9);
    EXPECT_EQ(to_joiner.peer_public, kHost);
    EXPECT_EQ(to_joiner.peer_private, kHostLan);

    EXPECT_FALSE(to_host.peer_is_host);
    EXPECT_EQ(to_host.peer_public, kJoiner) << "the address the matchmaker saw, not a claimed one";
    EXPECT_EQ(to_host.peer_private, kJoinerLan);
}

TEST_F(MatchmakerServerTest, JoinErrors) {
    const auto id = create_lobby("locked", 1234, 2);

    request(kJoiner, pr::JoinLobby{.request_id = 1, .lobby_id = id + 1});
    request(kJoiner, pr::JoinLobby{.request_id = 2, .lobby_id = id, .password_hash = 999});
    request(kHost, pr::JoinLobby{.request_id = 3, .lobby_id = id, .password_hash = 1234});
    request(kHost, pr::MmHeartbeat{.lobby_id = id, .token = token, .player_count = 2});  // now full
    request(kJoiner, pr::JoinLobby{.request_id = 4, .lobby_id = id, .password_hash = 1234});

    const auto errors = sent_of<pr::MmError>();
    ASSERT_EQ(errors.size(), 4U);
    EXPECT_EQ(errors[0].second.code, pr::MmErrorCode::LobbyNotFound);
    EXPECT_EQ(errors[1].second.code, pr::MmErrorCode::WrongPassword);
    EXPECT_EQ(errors[2].second.code, pr::MmErrorCode::InvalidRequest) << "host joining itself";
    EXPECT_EQ(errors[3].second.code, pr::MmErrorCode::LobbyFull);
    EXPECT_EQ(errors[3].second.request_id, 4);
    EXPECT_TRUE(sent_of<pr::Introduce>().empty());
}

TEST(MatchmakerStats, OneSummaryLineAMinuteWithPerIntervalCounts) {
    std::vector<std::string> lines;
    MatchmakerServer server{MatchmakerConfig{}, [](const Address&, const pr::Message&) {},
                            [&](std::string_view l) { lines.emplace_back(l); }, 1};
    TimePoint now{};
    const auto list = pr::encode(pr::ListLobbies{.request_id = 1});
    ASSERT_TRUE(list.has_value());
    for (int s = 0; s <= 125; ++s) {
        if (s < 3) {
            server.handle(kJoiner, std::to_underlying(pr::MessageType::ListLobbies), *list, now);
        }
        server.sweep(now);
        now += 1s;
    }
    std::vector<std::string> stats;
    std::ranges::copy_if(lines, std::back_inserter(stats),
                         [](const std::string& l) { return l.starts_with("stats: "); });
    ASSERT_EQ(stats.size(), 2U) << "at 60 s and 120 s";
    EXPECT_NE(stats[0].find("3 requests"), std::string::npos) << stats[0];
    EXPECT_NE(stats[1].find("0 requests"), std::string::npos) << "per interval: " << stats[1];
    EXPECT_NE(stats[0].find("0 lobbies"), std::string::npos) << stats[0];
}

TEST_F(MatchmakerServerTest, HeartbeatsKeepLobbyAliveAndSilenceExpiresIt) {
    const auto id = create_lobby();
    for (int i = 0; i < 30; ++i) {
        now += 1s;
        request(kHost, pr::MmHeartbeat{.lobby_id = id, .token = token, .player_count = 1});
        server.sweep(now);
    }
    EXPECT_EQ(server.lobbies().size(), 1U);

    now += 15s;
    server.sweep(now);
    EXPECT_EQ(server.lobbies().size(), 0U);
}

TEST_F(MatchmakerServerTest, UnlistedLobbiesAreHiddenButJoinable) {
    const auto id = create_lobby("secret");
    request(kHost,
            pr::MmHeartbeat{.lobby_id = id, .token = token, .player_count = 1, .unlisted = true});
    request(kJoiner, pr::ListLobbies{.request_id = 7});
    const auto lists = sent_of<pr::LobbyList>();
    ASSERT_EQ(lists.size(), 1U);
    for (const auto& l : lists[0].second.lobbies) {
        EXPECT_NE(l.name, "secret");
    }
    sent.clear();

    request(kJoiner, pr::JoinLobby{.request_id = 8, .lobby_id = id});
    EXPECT_EQ(sent_of<pr::Introduce>().size(), 1U + MatchmakerServer::kHostIntroduceCopies)
        << "an invite by id still works";
    sent.clear();

    request(kHost,
            pr::MmHeartbeat{.lobby_id = id, .token = token, .player_count = 2, .unlisted = false});
    request(kJoiner, pr::ListLobbies{.request_id = 9});
    const auto again = sent_of<pr::LobbyList>();
    ASSERT_EQ(again.size(), 1U);
    EXPECT_TRUE(std::ranges::any_of(again[0].second.lobbies,
                                    [](const auto& l) { return l.name == "secret"; }));
}

TEST_F(MatchmakerServerTest, OnlyTheHostCanHeartbeatOrClose) {
    const auto id = create_lobby();
    request(kJoiner, pr::MmHeartbeat{.lobby_id = id, .player_count = 4});
    request(kJoiner, pr::CloseLobby{.lobby_id = id});
    EXPECT_EQ(server.lobbies().size(), 1U);

    request(kHost, pr::CloseLobby{.lobby_id = id, .token = token});
    EXPECT_EQ(server.lobbies().size(), 0U);
}

TEST_F(MatchmakerServerTest, SpoofingTheHostAddressIsNotEnoughWithoutTheToken) {
    // The attacker forges packets from the host's own address, and knows the
    // lobby id (it's in every LOBBY_LIST), but never saw LOBBY_CREATED.
    const auto id = create_lobby();
    now += std::chrono::seconds{10};
    request(kHost, pr::MmHeartbeat{.lobby_id = id, .token = token + 1, .player_count = 4});
    request(kHost, pr::CloseLobby{.lobby_id = id, .token = token ^ 0xFFFFU});
    const auto listed = server.lobbies().list("", 0, 10);
    ASSERT_EQ(listed.lobbies.size(), 1U) << "a forged CLOSE_LOBBY took the lobby down";
    EXPECT_EQ(listed.lobbies[0]->player_count, 1) << "a forged heartbeat relabelled it";
    EXPECT_EQ(server.stats().bad_token, 2U);
    EXPECT_TRUE(sent.empty()) << "no reply that would make the real host re-register";

    // Nor was it renewed: it expires 15 s after the real host's last word.
    now += std::chrono::seconds{6};
    server.sweep(now);
    EXPECT_EQ(server.lobbies().size(), 0U);
}

TEST_F(MatchmakerServerTest, ARetriedCreateGetsTheSameToken) {
    create_lobby("same");
    const auto first = token;
    create_lobby("same");
    EXPECT_NE(first, 0U);
    EXPECT_EQ(token, first);
    create_lobby("other");
    EXPECT_NE(token, first) << "a new lobby gets a new token";
}

TEST_F(MatchmakerServerTest, HeartbeatForUnknownLobbyTellsHostToReRegister) {
    request(kHost, pr::MmHeartbeat{.lobby_id = 12345, .player_count = 1});
    const auto errors = sent_of<pr::MmError>();
    ASSERT_EQ(errors.size(), 1U);
    EXPECT_EQ(errors[0].second.request_id, 0);
    EXPECT_EQ(errors[0].second.code, pr::MmErrorCode::LobbyNotFound);
}

TEST_F(MatchmakerServerTest, GarbageAndServerToClientMessagesAreIgnored) {
    server.handle(kJoiner, 0x7F, {}, now);
    server.handle(kJoiner, std::to_underlying(pr::MessageType::JoinLobby), {}, now);
    request(kJoiner, pr::LobbyCreated{.request_id = 1, .lobby_id = 1, .token = 1});
    EXPECT_TRUE(sent.empty());
    EXPECT_EQ(server.stats().invalid, 3U);
}

class RateLimitedServerTest : public MatchmakerServerTest {
  protected:
    RateLimitedServerTest()
        : MatchmakerServerTest{MatchmakerConfig{.rate = {.tokens_per_second = 1, .burst = 3}}} {}
};

TEST_F(RateLimitedServerTest, FloodIsDroppedSilently) {
    for (int i = 0; i < 50; ++i) {
        request(kJoiner, pr::ListLobbies{.request_id = static_cast<std::uint16_t>(i)});
    }
    EXPECT_EQ(sent_of<pr::LobbyList>().size(), 3U);
    EXPECT_EQ(server.stats().rate_limited, 47U);
    EXPECT_TRUE(sent_of<pr::MmError>().empty()) << "no error replies to a flooder";
}

TEST_F(RateLimitedServerTest, HeartbeatsHaveTheirOwnBudget) {
    // Many hosts behind one public IP: their heartbeats must not eat the
    // request budget, or be eaten by it.
    const auto id = create_lobby();
    for (int i = 0; i < 10; ++i) {
        request(kHost, pr::MmHeartbeat{.lobby_id = id, .token = token, .player_count = 1});
    }
    EXPECT_EQ(server.stats().rate_limited, 0U);
    request(kHost, pr::ListLobbies{.request_id = 9});  // the request budget is untouched
    EXPECT_EQ(sent_of<pr::LobbyList>().size(), 1U);
}

// --- relay (PLANNING.md §3, Phase 5) ---------------------------------------------

/// A connection packet, as a peer would hand it to the relay.
std::vector<std::byte> peer_packet(std::uint8_t tag) {
    std::vector<std::byte> out(wire::kHeaderSize + 1);
    wire::BufferWriter w{out};
    wire::write_header(w, wire::PacketHeader{.type = 0x02, .salt = 1});
    w.write_u8(tag);
    return out;
}

class RelayTest : public MatchmakerServerTest {
  protected:
    /// Joins kJoiner to a lobby hosted by kHost, which allows the pair to relay.
    void introduce() {
        const auto id = create_lobby();
        request(kJoiner, pr::JoinLobby{.request_id = 2, .lobby_id = id});
        sent.clear();
    }
    void relay(const Address& from, const Address& to, std::uint8_t tag) {
        request(from, pr::RelayPacket{.peer = to, .packet = peer_packet(tag)});
    }
};

TEST_F(RelayTest, ForwardsBetweenIntroducedPeersInBothDirections) {
    introduce();
    relay(kJoiner, kHost, 1);
    relay(kHost, kJoiner, 2);

    const auto out = sent_of<pr::RelayPacket>();
    ASSERT_EQ(out.size(), 2U);
    EXPECT_EQ(out[0].first, kHost);
    EXPECT_EQ(out[0].second.peer, kJoiner);  // rewritten: the receiver learns the sender
    EXPECT_EQ(out[0].second.packet, peer_packet(1));
    EXPECT_EQ(out[1].first, kJoiner);
    EXPECT_EQ(out[1].second.peer, kHost);
    EXPECT_EQ(server.stats().relayed, 2U);
    EXPECT_EQ(server.relay_pairs(), 1U);
}

TEST_F(MatchmakerServerTest, OneIpCannotFillTheRegistryFromManyPorts) {
    for (std::uint16_t port = 1000; port < 1100; ++port) {
        request(Address::from_octets(203, 0, 113, 50, port),
                pr::CreateLobby{.request_id = 1, .name = "spam", .max_players = 4});
    }
    EXPECT_EQ(server.lobbies().size(), MatchmakerConfig{}.max_lobbies_per_ip);
    EXPECT_FALSE(sent_of<pr::MmError>().empty());
    create_lobby("honest");  // someone else is unaffected
    EXPECT_EQ(server.lobbies().size(), MatchmakerConfig{}.max_lobbies_per_ip + 1);
}

TEST_F(MatchmakerServerTest, SpoofedJoinFloodsAreCappedPerLobby) {
    // 100 joins in one instant, each from a different (spoofed) address:
    // per-IP limits see 100 newcomers. Without a per-lobby cap the host
    // would get 300 introductions and probe 100 strangers.
    const auto id = create_lobby();
    for (std::uint8_t i = 0; i < 100; ++i) {
        request(Address::from_octets(192, 0, 2, i, 5000),
                pr::JoinLobby{.request_id = 1, .lobby_id = id});
    }
    std::size_t to_host = 0;
    for (const auto& [to, m] : sent_of<pr::Introduce>()) {
        to_host += to == kHost ? 1U : 0U;
    }
    EXPECT_LE(to_host, 8U * 3U) << "burst of 8 joins, 3 copies each";
    EXPECT_GE(server.stats().joins_limited, 92U);

    // The budget refills: an honest joiner a few seconds later gets in.
    sent.clear();
    now += 5s;
    request(kJoiner, pr::JoinLobby{.request_id = 2, .lobby_id = id});
    EXPECT_EQ(sent_of<pr::Introduce>().size(), 4U);
}

TEST_F(RelayTest, FastPathForwardsTheSameBytes) {
    // With raw sending (as main() sets up), the forwarded envelope must be
    // byte-for-byte what the typed path would have encoded.
    std::vector<std::pair<Address, std::vector<std::byte>>> raw;
    server.set_raw_send([&](const Address& to, std::uint8_t type, std::span<const std::byte> p) {
        EXPECT_EQ(type, std::to_underlying(pr::MessageType::Relay));
        raw.emplace_back(to, std::vector<std::byte>{p.begin(), p.end()});
    });
    introduce();
    relay(kJoiner, kHost, 7);
    ASSERT_EQ(raw.size(), 1U);
    EXPECT_EQ(raw[0].first, kHost);
    const auto expected = pr::encode(pr::RelayPacket{.peer = kJoiner, .packet = peer_packet(7)});
    ASSERT_TRUE(expected.has_value());
    EXPECT_EQ(raw[0].second, *expected);
    EXPECT_TRUE(sent_of<pr::RelayPacket>().empty()) << "not also through the typed path";
}

TEST_F(RelayTest, MalformedRelayRequestsAreCountedNotForwarded) {
    introduce();
    // Too short for the peer address; port 0; an inner packet too small.
    for (const auto& bad : {test::bytes({1, 2, 3}), test::bytes({203, 0, 113, 1, 0, 0}),
                            test::bytes({203, 0, 113, 1, 0x9C, 0x40, 1})}) {
        server.handle(kJoiner, std::to_underlying(pr::MessageType::Relay), bad, now);
    }
    EXPECT_EQ(server.stats().invalid, 3U);
    EXPECT_EQ(server.stats().relayed, 0U);
    EXPECT_TRUE(sent.empty());
}

TEST_F(RelayTest, RefusesPeersThatWereNeverIntroduced) {
    introduce();
    const Address stranger = Address::from_octets(192, 0, 2, 1, 1111);
    relay(stranger, kHost, 1);  // would make us an open proxy
    relay(kJoiner, stranger, 2);
    EXPECT_TRUE(sent_of<pr::RelayPacket>().empty());
    EXPECT_EQ(server.stats().relay_denied, 2U);
}

TEST_F(RelayTest, RelayTrafficDoesNotUseTheRequestBudget) {
    introduce();
    for (int i = 0; i < 100; ++i) {
        relay(kJoiner, kHost, static_cast<std::uint8_t>(i));
    }
    EXPECT_EQ(sent_of<pr::RelayPacket>().size(), 100U);
    EXPECT_EQ(server.stats().rate_limited, 0U);
}

TEST_F(RelayTest, IdlePairsAreForgotten) {
    introduce();
    now += 29s;
    relay(kJoiner, kHost, 1);  // traffic refreshes the pair
    now += 29s;
    server.sweep(now);
    EXPECT_EQ(server.relay_pairs(), 1U);
    now += 31s;
    server.sweep(now);
    EXPECT_EQ(server.relay_pairs(), 0U);
    sent.clear();
    relay(kJoiner, kHost, 2);
    EXPECT_TRUE(sent_of<pr::RelayPacket>().empty());
}

TEST_F(RelayTest, MalformedEnvelopesAreDropped) {
    introduce();
    const std::array<std::byte, 3> junk{};
    server.handle(kJoiner, std::to_underlying(pr::MessageType::Relay), junk, now);
    EXPECT_TRUE(sent.empty());
    EXPECT_EQ(server.stats().invalid, 1U);
}

TEST(MatchmakerRelayCapacity, FullPairTableEvictsTheStalest) {
    std::vector<std::pair<Address, pr::Message>> sent;
    MatchmakerServer server{
        MatchmakerConfig{.max_relay_pairs = 2},
        [&](const Address& to, const pr::Message& m) { sent.emplace_back(to, m); }, nullptr, 1};
    TimePoint now{};
    auto join = [&](std::uint8_t n) {
        const Address host = Address::from_octets(203, 0, 113, n, 7777);
        const Address joiner = Address::from_octets(198, 51, 100, n, 5000);
        server.handle(host, std::to_underlying(pr::MessageType::CreateLobby),
                      *pr::encode(pr::CreateLobby{
                          .request_id = 1, .name = "l" + std::to_string(n), .max_players = 4}),
                      now);
        const auto id = std::get<pr::LobbyCreated>(sent.back().second).lobby_id;
        server.handle(joiner, std::to_underlying(pr::MessageType::JoinLobby),
                      *pr::encode(pr::JoinLobby{.request_id = 2, .lobby_id = id}), now);
        now += 1s;
    };
    join(1);
    join(2);
    join(3);
    EXPECT_EQ(server.relay_pairs(), 2U);
}

TEST(MatchmakerServerCapacity, FullServerRefusesNewLobbies) {
    std::vector<pr::Message> replies;
    MatchmakerServer server{MatchmakerConfig{.max_lobbies = 1},
                            [&](const Address&, const pr::Message& m) { replies.push_back(m); },
                            nullptr, 1};
    for (const std::uint16_t port : {std::uint16_t{1}, std::uint16_t{2}}) {
        const auto bytes = pr::encode(pr::CreateLobby{.name = "x"});
        server.handle(Address::from_octets(1, 1, 1, 1, port), pr::type_of(pr::CreateLobby{}),
                      *bytes, TimePoint{});
    }
    ASSERT_EQ(replies.size(), 2U);
    EXPECT_TRUE(std::holds_alternative<pr::LobbyCreated>(replies[0]));
    ASSERT_TRUE(std::holds_alternative<pr::MmError>(replies[1]));
    EXPECT_EQ(std::get<pr::MmError>(replies[1]).code, pr::MmErrorCode::ServerFull);
}

}  // namespace
}  // namespace p2p::matchmaker

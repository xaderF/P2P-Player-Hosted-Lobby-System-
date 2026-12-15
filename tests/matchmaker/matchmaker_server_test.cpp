// MatchmakerServer driven directly: decoded requests in, captured replies out.

#include "matchmaker/matchmaker_server.hpp"

#include <gtest/gtest.h>

#include <utility>
#include <vector>

#include "protocol/codec.hpp"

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
        return created.empty() ? 0 : created.back().second.lobby_id;
    }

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
    ASSERT_EQ(intros.size(), 2U);
    const auto& to_joiner = intros[0].first == kJoiner ? intros[0].second : intros[1].second;
    const auto& to_host = intros[0].first == kHost ? intros[0].second : intros[1].second;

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
    request(kHost, pr::MmHeartbeat{.lobby_id = id, .player_count = 2});  // now full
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

TEST_F(MatchmakerServerTest, HeartbeatsKeepLobbyAliveAndSilenceExpiresIt) {
    const auto id = create_lobby();
    for (int i = 0; i < 30; ++i) {
        now += 1s;
        request(kHost, pr::MmHeartbeat{.lobby_id = id, .player_count = 1});
        server.sweep(now);
    }
    EXPECT_EQ(server.lobbies().size(), 1U);

    now += 15s;
    server.sweep(now);
    EXPECT_EQ(server.lobbies().size(), 0U);
}

TEST_F(MatchmakerServerTest, OnlyTheHostCanHeartbeatOrClose) {
    const auto id = create_lobby();
    request(kJoiner, pr::MmHeartbeat{.lobby_id = id, .player_count = 4});
    request(kJoiner, pr::CloseLobby{.lobby_id = id});
    EXPECT_EQ(server.lobbies().size(), 1U);

    request(kHost, pr::CloseLobby{.lobby_id = id});
    EXPECT_EQ(server.lobbies().size(), 0U);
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
    request(kJoiner, pr::LobbyCreated{.request_id = 1, .lobby_id = 1});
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

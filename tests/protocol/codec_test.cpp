#include "protocol/codec.hpp"

#include <gtest/gtest.h>

#include <string>

#include "protocol/password.hpp"
#include "support/memory_network.hpp"
#include "wire/buffer.hpp"

namespace p2p::protocol {
namespace {

using platform::Address;

/// One valid instance of every message type.
std::vector<Message> samples() {
    const auto a = Address::from_octets(203, 0, 113, 7, 50000);
    const auto b = Address::from_octets(192, 168, 1, 20, 7777);
    return {
        CreateLobby{.request_id = 1,
                    .name = "friday night",
                    .max_players = 3,
                    .password_hash = 42,
                    .private_address = b},
        LobbyCreated{.request_id = 1, .lobby_id = 0xDEADBEEF, .token = 0x0123456789ABCDEFULL},
        ListLobbies{.request_id = 2, .search = "fri", .page = 1},
        LobbyList{
            .request_id = 2,
            .page = 0,
            .page_count = 1,
            .lobbies =
                {{.lobby_id = 5, .name = "a", .players = 1, .max_players = 4, .locked = false},
                 {.lobby_id = 6, .name = "b", .players = 2, .max_players = 2, .locked = true}}},
        LobbyList{.request_id = 3},
        JoinLobby{.request_id = 4, .lobby_id = 5, .password_hash = 0, .private_address = a},
        Introduce{.request_id = 4,
                  .lobby_id = 5,
                  .peer_is_host = true,
                  .peer_public = a,
                  .peer_private = b},
        MmHeartbeat{.lobby_id = 5, .token = 0xFFFFFFFF00000001ULL, .player_count = 2},
        MmHeartbeat{.lobby_id = 5, .token = 9, .player_count = 3, .unlisted = true},
        CloseLobby{.lobby_id = 5, .token = 1ULL << 63U},
        MmError{.request_id = 4, .code = MmErrorCode::WrongPassword},
        ConnectRequest{.version = kProtocolVersion, .name = "alice", .password_hash = 7},
        ConnectAccept{.player_id = 2, .host_id = 1},
        ConnectReject{.reason = RejectReason::LobbyFull},
        Chat{.sender_id = 2, .sender_name = "alice", .text = "hello, world"},
        Chat{.text = "client to host: no sender yet"},
        PlayerJoined{.player_id = 3, .name = "bob"},
        PlayerLeft{.player_id = 3, .reason = LeaveReason::TimedOut},
        Leave{.reason = LeaveReason::HostClosed},
        ConnectReject{.reason = RejectReason::Banned},
        LobbyState{.host_id = 1,
                   .max_players = 3,
                   .is_private = true,
                   .phase = LobbyPhase::Playing,
                   .members = {{.player_id = 1, .name = "alice", .ready = false},
                               {.player_id = 3, .name = "bob#2", .ready = true}}},
        SetReady{.ready = true},
        SetReady{.ready = false},
        RetryPunch{},
    };
}

TEST(Codec, EveryMessageRoundTrips) {
    for (const auto& original : samples()) {
        const auto bytes = encode(original);
        ASSERT_TRUE(bytes.has_value()) << "type 0x" << std::hex << int{type_of(original)};
        const auto decoded = decode(type_of(original), *bytes);
        ASSERT_TRUE(decoded.has_value()) << "type 0x" << std::hex << int{type_of(original)};
        EXPECT_EQ(*decoded, original);
    }
}

TEST(Codec, EveryMessageFitsInOnePacket) {
    // The largest message: a full page of lobbies with maximum-length names.
    LobbyList list{.request_id = 1, .page = 0, .page_count = 1, .lobbies = {}};
    for (std::uint32_t i = 1; i <= kLobbyPageSize; ++i) {
        list.lobbies.push_back({.lobby_id = i,
                                .name = std::string(kMaxLobbyName, 'x'),
                                .players = 4,
                                .max_players = 4,
                                .locked = true});
    }
    const auto bytes = encode(list);
    ASSERT_TRUE(bytes.has_value());
    EXPECT_LE(bytes->size(), transport::kMaxPayloadSize);
}

TEST(Codec, UnknownTypeIsRejected) {
    EXPECT_EQ(decode(0x7F, {}).error(), DecodeError::UnknownType);
    EXPECT_EQ(decode(0x02, {}).error(), DecodeError::UnknownType)
        << "transport control types aren't messages";
}

TEST(Codec, TruncatedAndPaddedPayloadsAreMalformed) {
    for (const auto& original : samples()) {
        auto bytes = *encode(original);
        const auto type = type_of(original);
        if (!bytes.empty()) {
            auto truncated = bytes;
            truncated.pop_back();
            EXPECT_EQ(decode(type, truncated).error(), DecodeError::Malformed)
                << "type 0x" << std::hex << int{type};
        }
        bytes.push_back(std::byte{0});
        EXPECT_EQ(decode(type, bytes).error(), DecodeError::Malformed)
            << "type 0x" << std::hex << int{type};
    }
}

TEST(Codec, OutOfRangeFieldsAreInvalid) {
    // Built by hand, as a hostile peer would.
    auto chat_bytes = [](std::string_view name, std::string_view text) {
        std::array<std::byte, 600> buf{};
        wire::BufferWriter w{buf};
        w.write_u8(1);
        w.write_string(name);
        w.write_string(text);
        return std::vector<std::byte>{w.written().begin(), w.written().end()};
    };
    const auto chat = std::to_underlying(MessageType::Chat);
    EXPECT_EQ(decode(chat, chat_bytes("bob", "")).error(), DecodeError::InvalidField)
        << "empty text";
    EXPECT_EQ(decode(chat, chat_bytes("bob", std::string(kMaxChatText + 1, 'x'))).error(),
              DecodeError::InvalidField);
    EXPECT_EQ(decode(chat, chat_bytes("bob", "\x1b[2Jcleared your screen")).error(),
              DecodeError::InvalidField)
        << "terminal escape sequences are refused";
    EXPECT_EQ(decode(chat, chat_bytes("b\nob", "hi")).error(), DecodeError::InvalidField);
    EXPECT_TRUE(decode(chat, chat_bytes("zoë", "héllo")).has_value()) << "UTF-8 is fine";

    // Enum out of range.
    EXPECT_EQ(decode(std::to_underlying(MessageType::Leave), test::bytes({9})).error(),
              DecodeError::InvalidField);
    EXPECT_EQ(decode(std::to_underlying(MessageType::ConnectReject), test::bytes({0})).error(),
              DecodeError::InvalidField);
    // Bool that is neither 0 nor 1.
    auto intro = *encode(Introduce{.request_id = 1, .lobby_id = 2, .peer_is_host = true});
    intro.at(6) = std::byte{2};
    EXPECT_EQ(decode(std::to_underlying(MessageType::Introduce), intro).error(),
              DecodeError::InvalidField);
    // Zero ids.
    EXPECT_EQ(decode(std::to_underlying(MessageType::JoinLobby), *encode(JoinLobby{.lobby_id = 1}))
                  .has_value(),
              true);
    auto join = *encode(JoinLobby{.lobby_id = 1});
    std::fill(join.begin() + 2, join.begin() + 6, std::byte{0});
    EXPECT_EQ(decode(std::to_underlying(MessageType::JoinLobby), join).error(),
              DecodeError::InvalidField);
}

TEST(Codec, LobbyStateIsValidated) {
    const LobbyState good{.host_id = 1,
                          .max_players = 4,
                          .is_private = false,
                          .phase = LobbyPhase::Waiting,
                          .members = {{.player_id = 1, .name = "alice", .ready = false},
                                      {.player_id = 2, .name = "bob", .ready = true}}};
    EXPECT_TRUE(encode(good).has_value());

    auto bad = good;
    bad.members.clear();
    EXPECT_FALSE(encode(bad).has_value()) << "no members (the host is always one)";
    bad = good;
    bad.host_id = 3;
    EXPECT_FALSE(encode(bad).has_value()) << "host not in the roster";
    bad = good;
    bad.members[1].player_id = 1;
    EXPECT_FALSE(encode(bad).has_value()) << "duplicate id";
    bad = good;
    std::swap(bad.members[0], bad.members[1]);
    EXPECT_FALSE(encode(bad).has_value()) << "unsorted";
    bad = good;
    bad.members[1].name = "b\x1b[0m";
    EXPECT_FALSE(encode(bad).has_value()) << "control characters";
    bad = good;
    bad.members.push_back({.player_id = 5, .name = "eve", .ready = false});
    EXPECT_FALSE(encode(bad).has_value()) << "id above kMaxPlayers";
    bad = good;
    bad.max_players = 9;
    EXPECT_FALSE(encode(bad).has_value());

    // Hand-made: phase 2, and a member count past the payload.
    auto bytes = *encode(good);
    bytes.at(3) = std::byte{2};
    EXPECT_EQ(decode(std::to_underlying(MessageType::LobbyState), bytes).error(),
              DecodeError::InvalidField);
    EXPECT_FALSE(decode(std::to_underlying(MessageType::LobbyState), test::bytes({1, 4, 0, 0, 200}))
                     .has_value());
    EXPECT_EQ(decode(std::to_underlying(MessageType::SetReady), test::bytes({2})).error(),
              DecodeError::InvalidField);
}

TEST(Codec, LobbyListCountIsCheckedBeforeAllocating) {
    // Claims 255 entries in a 5-byte payload.
    const auto bytes = test::bytes({0, 1, 0, 1, 255});
    EXPECT_FALSE(decode(std::to_underlying(MessageType::LobbyList), bytes).has_value());
}

TEST(Codec, EncodeRefusesInvalidMessages) {
    EXPECT_FALSE(encode(CreateLobby{.name = ""}).has_value());
    EXPECT_FALSE(encode(CreateLobby{.name = "ok", .max_players = 5}).has_value());
    EXPECT_FALSE(encode(CreateLobby{.name = std::string(kMaxLobbyName + 1, 'x')}).has_value());
    EXPECT_FALSE(encode(ConnectRequest{.name = std::string(kMaxPlayerName + 1, 'x')}).has_value());
    EXPECT_FALSE(encode(Chat{.text = ""}).has_value());
    EXPECT_FALSE(encode(LobbyCreated{.lobby_id = 0, .token = 1}).has_value());
    EXPECT_FALSE(encode(LobbyCreated{.lobby_id = 1, .token = 0}).has_value());
}

TEST(Password, HashIsStableAndZeroMeansNone) {
    EXPECT_EQ(password_hash(""), 0U);
    EXPECT_NE(password_hash("hunter2"), 0U);
    EXPECT_EQ(password_hash("hunter2"), password_hash("hunter2"));
    EXPECT_NE(password_hash("hunter2"), password_hash("hunter3"));
    static_assert(password_hash("a") == 0xE40C292CU, "FNV-1a reference value");
}

}  // namespace
}  // namespace p2p::protocol

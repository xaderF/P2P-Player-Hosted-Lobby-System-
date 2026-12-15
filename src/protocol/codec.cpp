#include "protocol/codec.hpp"

#include <algorithm>
#include <array>
#include <utility>

#include "wire/buffer.hpp"

namespace p2p::protocol {

namespace {

using wire::BufferReader;
using wire::BufferWriter;

// ---------------------------------------------------------------------------
// Field helpers
// ---------------------------------------------------------------------------

void write_address(BufferWriter& w, const platform::Address& a) {
    w.write_u32(a.ip());
    w.write_u16(a.port());
}

platform::Address read_address(BufferReader& r) {
    const auto ip = r.read_u32();
    const auto port = r.read_u16();
    return platform::Address{ip, port};
}

void write_bool(BufferWriter& w, bool value) {
    w.write_u8(value ? 1 : 0);
}

/// Strict: only 0 or 1 are valid; anything else fails the reader's check
/// via the returned flag.
bool read_bool(BufferReader& r, bool& ok) {
    const auto v = r.read_u8();
    ok = ok && v <= 1;
    return v == 1;
}

template <typename Enum>
bool enum_in_range(Enum value, Enum lo, Enum hi) {
    const auto v = std::to_underlying(value);
    return v >= std::to_underlying(lo) && v <= std::to_underlying(hi);
}

bool valid_search(std::string_view s) {
    return s.size() <= kMaxSearch && is_printable(s);
}

bool valid_max_players(std::uint8_t n) {
    return n >= kMinPlayers && n <= kMaxPlayers;
}

// ---------------------------------------------------------------------------
// Per-message: valid(), write(), read()
// ---------------------------------------------------------------------------

// CreateLobby
bool valid(const CreateLobby& m) {
    return is_valid_text(m.name, kMaxLobbyName) && valid_max_players(m.max_players);
}
void write(BufferWriter& w, const CreateLobby& m) {
    w.write_u16(m.request_id);
    w.write_string(m.name);
    w.write_u8(m.max_players);
    w.write_u32(m.password_hash);
    write_address(w, m.private_address);
}
bool read(BufferReader& r, CreateLobby& m) {
    m.request_id = r.read_u16();
    m.name = r.read_string();
    m.max_players = r.read_u8();
    m.password_hash = r.read_u32();
    m.private_address = read_address(r);
    return true;
}

// LobbyCreated
bool valid(const LobbyCreated& m) {
    return m.lobby_id != 0;
}
void write(BufferWriter& w, const LobbyCreated& m) {
    w.write_u16(m.request_id);
    w.write_u32(m.lobby_id);
}
bool read(BufferReader& r, LobbyCreated& m) {
    m.request_id = r.read_u16();
    m.lobby_id = r.read_u32();
    return true;
}

// ListLobbies
bool valid(const ListLobbies& m) {
    return valid_search(m.search);
}
void write(BufferWriter& w, const ListLobbies& m) {
    w.write_u16(m.request_id);
    w.write_string(m.search);
    w.write_u8(m.page);
}
bool read(BufferReader& r, ListLobbies& m) {
    m.request_id = r.read_u16();
    m.search = r.read_string();
    m.page = r.read_u8();
    return true;
}

// LobbyList
bool valid(const LobbyList& m) {
    if (m.lobbies.size() > kLobbyPageSize) {
        return false;
    }
    return std::ranges::all_of(m.lobbies, [](const LobbySummary& s) {
        return s.lobby_id != 0 && is_valid_text(s.name, kMaxLobbyName) &&
               valid_max_players(s.max_players) && s.players <= s.max_players;
    });
}
void write(BufferWriter& w, const LobbyList& m) {
    w.write_u16(m.request_id);
    w.write_u8(m.page);
    w.write_u8(m.page_count);
    w.write_u8(static_cast<std::uint8_t>(m.lobbies.size()));
    for (const auto& s : m.lobbies) {
        w.write_u32(s.lobby_id);
        w.write_string(s.name);
        w.write_u8(s.players);
        w.write_u8(s.max_players);
        write_bool(w, s.locked);
    }
}
bool read(BufferReader& r, LobbyList& m) {
    m.request_id = r.read_u16();
    m.page = r.read_u8();
    m.page_count = r.read_u8();
    const std::size_t count = r.read_u8();
    if (count > kLobbyPageSize) {
        return false;  // checked before allocating anything
    }
    bool ok = true;
    m.lobbies.resize(count);
    for (auto& s : m.lobbies) {
        s.lobby_id = r.read_u32();
        s.name = r.read_string();
        s.players = r.read_u8();
        s.max_players = r.read_u8();
        s.locked = read_bool(r, ok);
    }
    return ok;
}

// JoinLobby
bool valid(const JoinLobby& m) {
    return m.lobby_id != 0;
}
void write(BufferWriter& w, const JoinLobby& m) {
    w.write_u16(m.request_id);
    w.write_u32(m.lobby_id);
    w.write_u32(m.password_hash);
    write_address(w, m.private_address);
}
bool read(BufferReader& r, JoinLobby& m) {
    m.request_id = r.read_u16();
    m.lobby_id = r.read_u32();
    m.password_hash = r.read_u32();
    m.private_address = read_address(r);
    return true;
}

// Introduce
bool valid(const Introduce& m) {
    return m.lobby_id != 0;
}
void write(BufferWriter& w, const Introduce& m) {
    w.write_u16(m.request_id);
    w.write_u32(m.lobby_id);
    write_bool(w, m.peer_is_host);
    write_address(w, m.peer_public);
    write_address(w, m.peer_private);
}
bool read(BufferReader& r, Introduce& m) {
    bool ok = true;
    m.request_id = r.read_u16();
    m.lobby_id = r.read_u32();
    m.peer_is_host = read_bool(r, ok);
    m.peer_public = read_address(r);
    m.peer_private = read_address(r);
    return ok;
}

// MmHeartbeat
bool valid(const MmHeartbeat& m) {
    return m.lobby_id != 0 && m.player_count <= kMaxPlayers;
}
void write(BufferWriter& w, const MmHeartbeat& m) {
    w.write_u32(m.lobby_id);
    w.write_u8(m.player_count);
}
bool read(BufferReader& r, MmHeartbeat& m) {
    m.lobby_id = r.read_u32();
    m.player_count = r.read_u8();
    return true;
}

// CloseLobby
bool valid(const CloseLobby& m) {
    return m.lobby_id != 0;
}
void write(BufferWriter& w, const CloseLobby& m) {
    w.write_u32(m.lobby_id);
}
bool read(BufferReader& r, CloseLobby& m) {
    m.lobby_id = r.read_u32();
    return true;
}

// MmError
bool valid(const MmError& m) {
    return enum_in_range(m.code, MmErrorCode::InvalidRequest, MmErrorCode::ServerFull);
}
void write(BufferWriter& w, const MmError& m) {
    w.write_u16(m.request_id);
    w.write_u8(std::to_underlying(m.code));
}
bool read(BufferReader& r, MmError& m) {
    m.request_id = r.read_u16();
    m.code = static_cast<MmErrorCode>(r.read_u8());
    return true;
}

// ConnectRequest
bool valid(const ConnectRequest& m) {
    return is_valid_text(m.name, kMaxPlayerName);
}
void write(BufferWriter& w, const ConnectRequest& m) {
    w.write_u8(m.version);
    w.write_string(m.name);
    w.write_u32(m.password_hash);
}
bool read(BufferReader& r, ConnectRequest& m) {
    m.version = r.read_u8();
    m.name = r.read_string();
    m.password_hash = r.read_u32();
    return true;
}

// ConnectAccept
bool valid(const ConnectAccept& m) {
    return m.player_id != 0 && m.host_id != 0;
}
void write(BufferWriter& w, const ConnectAccept& m) {
    w.write_u8(m.player_id);
    w.write_u8(m.host_id);
}
bool read(BufferReader& r, ConnectAccept& m) {
    m.player_id = r.read_u8();
    m.host_id = r.read_u8();
    return true;
}

// ConnectReject
bool valid(const ConnectReject& m) {
    return enum_in_range(m.reason, RejectReason::LobbyFull, RejectReason::WrongPassword);
}
void write(BufferWriter& w, const ConnectReject& m) {
    w.write_u8(std::to_underlying(m.reason));
}
bool read(BufferReader& r, ConnectReject& m) {
    m.reason = static_cast<RejectReason>(r.read_u8());
    return true;
}

// Chat
bool valid(const Chat& m) {
    // sender_name may be empty in a client → host message.
    return m.sender_name.size() <= kMaxPlayerName && is_printable(m.sender_name) &&
           is_valid_text(m.text, kMaxChatText);
}
void write(BufferWriter& w, const Chat& m) {
    w.write_u8(m.sender_id);
    w.write_string(m.sender_name);
    w.write_string(m.text);
}
bool read(BufferReader& r, Chat& m) {
    m.sender_id = r.read_u8();
    m.sender_name = r.read_string();
    m.text = r.read_string();
    return true;
}

// PlayerJoined
bool valid(const PlayerJoined& m) {
    return m.player_id != 0 && is_valid_text(m.name, kMaxPlayerName);
}
void write(BufferWriter& w, const PlayerJoined& m) {
    w.write_u8(m.player_id);
    w.write_string(m.name);
}
bool read(BufferReader& r, PlayerJoined& m) {
    m.player_id = r.read_u8();
    m.name = r.read_string();
    return true;
}

// PlayerLeft
bool valid(const PlayerLeft& m) {
    return m.player_id != 0 && enum_in_range(m.reason, LeaveReason::Quit, LeaveReason::Kicked);
}
void write(BufferWriter& w, const PlayerLeft& m) {
    w.write_u8(m.player_id);
    w.write_u8(std::to_underlying(m.reason));
}
bool read(BufferReader& r, PlayerLeft& m) {
    m.player_id = r.read_u8();
    m.reason = static_cast<LeaveReason>(r.read_u8());
    return true;
}

// Leave
bool valid(const Leave& m) {
    return enum_in_range(m.reason, LeaveReason::Quit, LeaveReason::Kicked);
}
void write(BufferWriter& w, const Leave& m) {
    w.write_u8(std::to_underlying(m.reason));
}
bool read(BufferReader& r, Leave& m) {
    m.reason = static_cast<LeaveReason>(r.read_u8());
    return true;
}

// ---------------------------------------------------------------------------
// Dispatch
// ---------------------------------------------------------------------------

template <typename T>
std::expected<Message, DecodeError> decode_as(std::span<const std::byte> payload) {
    BufferReader reader{payload};
    T message{};
    const bool fields_ok = read(reader, message);
    if (!reader.done()) {
        return std::unexpected(DecodeError::Malformed);
    }
    if (!fields_ok || !valid(message)) {
        return std::unexpected(DecodeError::InvalidField);
    }
    return Message{std::move(message)};
}

}  // namespace

bool is_printable(std::string_view text) noexcept {
    // Rejects ASCII control characters (including ESC and DEL). Bytes >= 0x80
    // are allowed so UTF-8 names work.
    return std::ranges::none_of(text, [](char c) {
        const auto b = static_cast<unsigned char>(c);
        return b < 0x20 || b == 0x7F;
    });
}

bool is_valid_text(std::string_view text, std::size_t max) noexcept {
    return !text.empty() && text.size() <= max && is_printable(text);
}

std::uint8_t type_of(const Message& message) noexcept {
    return std::visit([](const auto& m) { return std::to_underlying(m.kType); }, message);
}

std::optional<std::vector<std::byte>> encode(const Message& message) {
    return std::visit(
        [](const auto& m) -> std::optional<std::vector<std::byte>> {
            if (!valid(m)) {
                return std::nullopt;
            }
            std::array<std::byte, transport::kMaxPayloadSize> buffer{};
            BufferWriter writer{buffer};
            write(writer, m);
            if (!writer.ok()) {
                return std::nullopt;
            }
            const auto bytes = writer.written();
            return std::vector<std::byte>{bytes.begin(), bytes.end()};
        },
        message);
}

std::expected<Message, DecodeError> decode(std::uint8_t type, std::span<const std::byte> payload) {
    switch (static_cast<MessageType>(type)) {
        case MessageType::CreateLobby:
            return decode_as<CreateLobby>(payload);
        case MessageType::LobbyCreated:
            return decode_as<LobbyCreated>(payload);
        case MessageType::ListLobbies:
            return decode_as<ListLobbies>(payload);
        case MessageType::LobbyList:
            return decode_as<LobbyList>(payload);
        case MessageType::JoinLobby:
            return decode_as<JoinLobby>(payload);
        case MessageType::Introduce:
            return decode_as<Introduce>(payload);
        case MessageType::MmHeartbeat:
            return decode_as<MmHeartbeat>(payload);
        case MessageType::CloseLobby:
            return decode_as<CloseLobby>(payload);
        case MessageType::MmError:
            return decode_as<MmError>(payload);
        case MessageType::ConnectRequest:
            return decode_as<ConnectRequest>(payload);
        case MessageType::ConnectAccept:
            return decode_as<ConnectAccept>(payload);
        case MessageType::ConnectReject:
            return decode_as<ConnectReject>(payload);
        case MessageType::Chat:
            return decode_as<Chat>(payload);
        case MessageType::PlayerJoined:
            return decode_as<PlayerJoined>(payload);
        case MessageType::PlayerLeft:
            return decode_as<PlayerLeft>(payload);
        case MessageType::Leave:
            return decode_as<Leave>(payload);
    }
    return std::unexpected(DecodeError::UnknownType);
}

}  // namespace p2p::protocol

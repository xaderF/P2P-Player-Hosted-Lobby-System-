#pragma once

// Every message the applications exchange (PLANNING.md §3). Plain structs:
// encoding and validation live in codec.hpp.
//
// Matchmaker messages are connectionless (Endpoint::send_raw); peer
// messages travel on a connection, on the channel named by kChannel.

#include <cstddef>
#include <cstdint>
#include <string>
#include <variant>
#include <vector>

#include "platform/address.hpp"
#include "transport/types.hpp"

namespace p2p::protocol {

inline constexpr std::uint8_t kProtocolVersion = 3;

inline constexpr std::size_t kMaxPlayerName = 16;
inline constexpr std::size_t kMaxLobbyName = 32;
inline constexpr std::size_t kMaxChatText = 200;
inline constexpr std::size_t kMaxSearch = 32;
inline constexpr std::uint8_t kMinPlayers = 2;
inline constexpr std::uint8_t kMaxPlayers = 4;
inline constexpr std::size_t kLobbyPageSize = 16;

/// PlayerInput::buttons bits.
namespace button {
inline constexpr std::uint8_t kUp = 1U << 0U;
inline constexpr std::uint8_t kDown = 1U << 1U;
inline constexpr std::uint8_t kLeft = 1U << 2U;
inline constexpr std::uint8_t kRight = 1U << 3U;
inline constexpr std::uint8_t kAll = kUp | kDown | kLeft | kRight;
}  // namespace button

enum class MessageType : std::uint8_t {
    // Matchmaker (connectionless).
    CreateLobby = 0x10,
    LobbyCreated = 0x11,
    ListLobbies = 0x12,
    LobbyList = 0x13,
    JoinLobby = 0x14,
    Introduce = 0x15,
    MmHeartbeat = 0x16,
    CloseLobby = 0x17,
    MmError = 0x18,
    Relay = 0x19,

    // Peer (on a connection).
    ConnectRequest = 0x30,
    ConnectAccept = 0x31,
    ConnectReject = 0x32,
    Chat = 0x33,
    PlayerJoined = 0x34,
    PlayerLeft = 0x35,
    Leave = 0x36,
    Punch = 0x37,  ///< Connectionless, peer to peer (hole punching).
    PlayerInput = 0x38,
    Snapshot = 0x39,
    LobbyState = 0x3A,
    SetReady = 0x3B,
    RetryPunch = 0x3C,
};

enum class MmErrorCode : std::uint8_t {
    InvalidRequest = 1,
    LobbyNotFound = 2,
    LobbyFull = 3,
    WrongPassword = 4,
    ServerFull = 5,
};

enum class RejectReason : std::uint8_t {
    LobbyFull = 1,
    VersionMismatch = 2,
    WrongPassword = 3,
    Banned = 4,  ///< Kicked from this lobby earlier in the session.
};

enum class LeaveReason : std::uint8_t {
    Quit = 0,
    HostClosed = 1,
    TimedOut = 2,
    Kicked = 3,
};

// ---------------------------------------------------------------------------
// Matchmaker messages
// ---------------------------------------------------------------------------

/// Requests carry a request_id that the reply echoes, so a client can match
/// replies to retries and ignore stale ones.

struct CreateLobby {
    static constexpr auto kType = MessageType::CreateLobby;
    std::uint16_t request_id = 0;
    std::string name{};
    std::uint8_t max_players = kMaxPlayers;
    std::uint32_t password_hash = 0;      ///< 0 = no password.
    platform::Address private_address{};  ///< Host's LAN address (same-LAN case, Phase 5).
    friend bool operator==(const CreateLobby&, const CreateLobby&) = default;
};

struct LobbyCreated {
    static constexpr auto kType = MessageType::LobbyCreated;
    std::uint16_t request_id = 0;
    std::uint32_t lobby_id = 0;
    /// Proves later HEARTBEAT and CLOSE_LOBBY come from the host. Sent only
    /// to the host's address, so a spoofer who knows that address still
    /// can't renew, relabel or close the lobby.
    std::uint64_t token = 0;
    friend bool operator==(const LobbyCreated&, const LobbyCreated&) = default;
};

struct ListLobbies {
    static constexpr auto kType = MessageType::ListLobbies;
    std::uint16_t request_id = 0;
    std::string search{};  ///< Case-insensitive substring; empty = all.
    std::uint8_t page = 0;
    friend bool operator==(const ListLobbies&, const ListLobbies&) = default;
};

struct LobbySummary {
    std::uint32_t lobby_id = 0;
    std::string name{};
    std::uint8_t players = 0;
    std::uint8_t max_players = 0;
    bool locked = false;  ///< Password-protected.
    friend bool operator==(const LobbySummary&, const LobbySummary&) = default;
};

struct LobbyList {
    static constexpr auto kType = MessageType::LobbyList;
    std::uint16_t request_id = 0;
    std::uint8_t page = 0;
    std::uint8_t page_count = 0;
    std::vector<LobbySummary> lobbies{};  ///< At most kLobbyPageSize.
    friend bool operator==(const LobbyList&, const LobbyList&) = default;
};

struct JoinLobby {
    static constexpr auto kType = MessageType::JoinLobby;
    std::uint16_t request_id = 0;
    std::uint32_t lobby_id = 0;
    std::uint32_t password_hash = 0;
    platform::Address private_address{};
    friend bool operator==(const JoinLobby&, const JoinLobby&) = default;
};

/// Sent to both the host and the joiner: "here is the peer you should talk to".
struct Introduce {
    static constexpr auto kType = MessageType::Introduce;
    std::uint16_t request_id = 0;  ///< The joiner's JoinLobby request_id; 0 to the host.
    std::uint32_t lobby_id = 0;
    bool peer_is_host = false;
    platform::Address peer_public{};   ///< As seen by the matchmaker.
    platform::Address peer_private{};  ///< As reported by the peer itself.
    friend bool operator==(const Introduce&, const Introduce&) = default;
};

/// Host → matchmaker every second: keeps the lobby listed and the host's
/// NAT mapping to the matchmaker open.
struct MmHeartbeat {
    static constexpr auto kType = MessageType::MmHeartbeat;
    std::uint32_t lobby_id = 0;
    std::uint64_t token = 0;  ///< From LOBBY_CREATED.
    std::uint8_t player_count = 0;
    /// Private lobby: left out of LOBBY_LIST, but still joinable by id.
    bool unlisted = false;
    friend bool operator==(const MmHeartbeat&, const MmHeartbeat&) = default;
};

struct CloseLobby {
    static constexpr auto kType = MessageType::CloseLobby;
    std::uint32_t lobby_id = 0;
    std::uint64_t token = 0;  ///< From LOBBY_CREATED.
    friend bool operator==(const CloseLobby&, const CloseLobby&) = default;
};

struct MmError {
    static constexpr auto kType = MessageType::MmError;
    std::uint16_t request_id = 0;
    MmErrorCode code = MmErrorCode::InvalidRequest;
    friend bool operator==(const MmError&, const MmError&) = default;
};

/// A peer packet forwarded by the matchmaker when hole punching fails.
/// Client → mm: `peer` is the destination. mm → client: `peer` is the
/// source. `packet` is a whole transport packet (header included), opaque
/// to the matchmaker. Only peers the matchmaker introduced may relay to
/// each other.
struct RelayPacket {
    static constexpr auto kType = MessageType::Relay;
    platform::Address peer{};
    std::vector<std::byte> packet{};
    friend bool operator==(const RelayPacket&, const RelayPacket&) = default;
};

// ---------------------------------------------------------------------------
// Peer messages
// ---------------------------------------------------------------------------

/// Hole-punch probe, sent connectionless to every candidate address of the
/// peer the matchmaker introduced. A probe that arrives proves that path
/// works; the receiver answers with `reply = true` so the sender learns it
/// too.
struct Punch {
    static constexpr auto kType = MessageType::Punch;
    std::uint32_t lobby_id = 0;
    bool reply = false;
    friend bool operator==(const Punch&, const Punch&) = default;
};

struct ConnectRequest {
    static constexpr auto kType = MessageType::ConnectRequest;
    static constexpr auto kChannel = transport::Channel::Reliable;
    std::uint8_t version = kProtocolVersion;
    std::string name{};
    std::uint32_t password_hash = 0;
    friend bool operator==(const ConnectRequest&, const ConnectRequest&) = default;
};

struct ConnectAccept {
    static constexpr auto kType = MessageType::ConnectAccept;
    static constexpr auto kChannel = transport::Channel::Reliable;
    std::uint8_t player_id = 0;
    std::uint8_t host_id = 0;
    friend bool operator==(const ConnectAccept&, const ConnectAccept&) = default;
};

struct ConnectReject {
    static constexpr auto kType = MessageType::ConnectReject;
    static constexpr auto kChannel = transport::Channel::Reliable;
    RejectReason reason = RejectReason::LobbyFull;
    friend bool operator==(const ConnectReject&, const ConnectReject&) = default;
};

/// Client → host: only `text` is used; the host fills in the sender.
/// Host → everyone: the authoritative, attributed line.
struct Chat {
    static constexpr auto kType = MessageType::Chat;
    static constexpr auto kChannel = transport::Channel::Reliable;
    std::uint8_t sender_id = 0;
    std::string sender_name{};
    std::string text{};
    friend bool operator==(const Chat&, const Chat&) = default;
};

struct PlayerJoined {
    static constexpr auto kType = MessageType::PlayerJoined;
    static constexpr auto kChannel = transport::Channel::Reliable;
    std::uint8_t player_id = 0;
    std::string name{};
    friend bool operator==(const PlayerJoined&, const PlayerJoined&) = default;
};

struct PlayerLeft {
    static constexpr auto kType = MessageType::PlayerLeft;
    static constexpr auto kChannel = transport::Channel::Reliable;
    std::uint8_t player_id = 0;
    LeaveReason reason = LeaveReason::Quit;
    friend bool operator==(const PlayerLeft&, const PlayerLeft&) = default;
};

/// Sent just before disconnecting, so the other side knows why.
struct Leave {
    static constexpr auto kType = MessageType::Leave;
    static constexpr auto kChannel = transport::Channel::Reliable;
    LeaveReason reason = LeaveReason::Quit;
    friend bool operator==(const Leave&, const Leave&) = default;
};

/// Client → host, 20 times a second and whenever it changes: which
/// buttons are held. The state is resent, not edges, so a lost packet
/// only delays it.
struct PlayerInput {
    static constexpr auto kType = MessageType::PlayerInput;
    static constexpr auto kChannel = transport::Channel::Unreliable;
    std::uint8_t buttons = 0;  ///< button::k* bits.
    friend bool operator==(const PlayerInput&, const PlayerInput&) = default;
};

struct SnapshotPlayer {
    std::uint8_t player_id = 0;
    std::int16_t x = 0;  ///< Quantized; see game/world.hpp.
    std::int16_t y = 0;
    friend bool operator==(const SnapshotPlayer&, const SnapshotPlayer&) = default;
};

/// Host → everyone, 20 times a second: where every square is.
struct Snapshot {
    static constexpr auto kType = MessageType::Snapshot;
    static constexpr auto kChannel = transport::Channel::Unreliable;
    std::uint32_t tick = 0;                 ///< Host simulation tick (60 Hz).
    std::vector<SnapshotPlayer> players{};  ///< At most kMaxPlayers.
    friend bool operator==(const Snapshot&, const Snapshot&) = default;
};

enum class LobbyPhase : std::uint8_t {
    Waiting = 0,  ///< Ready-up; squares stay put.
    Playing = 1,  ///< The host started the game; everyone moves.
};

struct LobbyMember {
    std::uint8_t player_id = 0;
    std::string name{};
    bool ready = false;
    friend bool operator==(const LobbyMember&, const LobbyMember&) = default;
};

/// Host → everyone, whenever anything in it changes: the whole roster and
/// the lobby's settings. Small (≤ 4 players), so it is always sent whole:
/// a client can't drift out of step, and new fields don't need new
/// message types (PLANNING.md §7). PLAYER_JOINED/PLAYER_LEFT remain as
/// notices for the chat log.
struct LobbyState {
    static constexpr auto kType = MessageType::LobbyState;
    static constexpr auto kChannel = transport::Channel::Reliable;
    std::uint8_t host_id = 0;
    std::uint8_t max_players = kMaxPlayers;
    bool is_private = false;
    LobbyPhase phase = LobbyPhase::Waiting;
    std::vector<LobbyMember> members{};  ///< By player id, host included; ≤ kMaxPlayers.
    friend bool operator==(const LobbyState&, const LobbyState&) = default;
};

/// Client → host: toggle "ready" (only while the lobby is Waiting).
/// Host-only actions (kick, privacy, start/reset) have no message: the
/// host performs them locally, so there is nothing for a client to forge.
struct SetReady {
    static constexpr auto kType = MessageType::SetReady;
    static constexpr auto kChannel = transport::Channel::Reliable;
    bool ready = false;
    friend bool operator==(const SetReady&, const SetReady&) = default;
};

/// Joiner → host, over a relayed connection: "let's both try punching a
/// direct path again, starting now". Hole punching through two routers
/// needs both sides probing at once, so the joiner can't retry alone.
struct RetryPunch {
    static constexpr auto kType = MessageType::RetryPunch;
    static constexpr auto kChannel = transport::Channel::Reliable;
    friend bool operator==(const RetryPunch&, const RetryPunch&) = default;
};

using Message =
    std::variant<CreateLobby, LobbyCreated, ListLobbies, LobbyList, JoinLobby, Introduce,
                 MmHeartbeat, CloseLobby, MmError, RelayPacket, ConnectRequest, ConnectAccept,
                 ConnectReject, Chat, PlayerJoined, PlayerLeft, Leave, Punch, PlayerInput, Snapshot,
                 LobbyState, SetReady, RetryPunch>;

}  // namespace p2p::protocol

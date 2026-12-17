#pragma once

// Vocabulary shared across the transport layer.

#include <cstddef>
#include <cstdint>
#include <vector>

#include "wire/header.hpp"

namespace p2p::transport {

enum class Channel : std::uint8_t {
    Reliable,    ///< Ordered, delivered exactly once.
    Unreliable,  ///< Sequenced: may be lost; never delivered older-than-newest.
};

/// Packet types owned by the transport itself. Application message types
/// must be >= kFirstUserType so the two can never collide.
enum class ControlType : std::uint8_t {
    Hello = 0x01,       ///< Connection request; repeated until answered.
    KeepAlive = 0x02,   ///< 1 s heartbeat when idle. Asks the peer for an Ack.
    Disconnect = 0x03,  ///< Polite goodbye (sent a few times, unreliably).
    Ack = 0x04,         ///< Pure acknowledgement. Never acked itself, so two
                        ///< peers can't end up acking each other's acks forever.
    Bundle = 0x05,      ///< Several reliable messages in one packet. Body:
                        ///< entries of [type u8][id u16][length u16][payload].
};

/// Bytes each message adds inside a Bundle (type, id, length).
inline constexpr std::size_t kBundleEntryOverhead = 5;
/// Most messages one Bundle carries (and one packet's ack can ack).
inline constexpr std::size_t kMaxBundleMessages = 16;

inline constexpr std::uint8_t kFirstUserType = 0x10;

/// Bytes a reliable message adds after the header (its u16 message id).
inline constexpr std::size_t kReliableOverhead = 2;

/// Bytes the matchmaker relay wraps around a forwarded packet: its own
/// connectionless header plus the peer's ip:port (PLANNING.md §3, RELAY).
inline constexpr std::size_t kRelayOverhead = wire::kHeaderSize + 6;

/// Largest application payload on either channel. Leaves room for the relay
/// envelope, so any packet a connection sends can also be relayed whole.
inline constexpr std::size_t kMaxPayloadSize =
    wire::kMaxPacketSize - wire::kHeaderSize - kReliableOverhead - kRelayOverhead;

/// Largest connectionless payload (no reliable header, never relayed). The
/// relay envelope itself is the biggest one: kRelayOverhead + a full packet.
inline constexpr std::size_t kMaxRawPayloadSize = wire::kMaxPacketSize - wire::kHeaderSize;

/// Largest packet a connection may produce (so its relay envelope still fits).
inline constexpr std::size_t kMaxConnectionPacketSize = wire::kMaxPacketSize - kRelayOverhead;
static_assert(kMaxConnectionPacketSize == wire::kHeaderSize + kReliableOverhead + kMaxPayloadSize);

/// One application message handed up from a connection.
struct Delivery {
    Channel channel = Channel::Reliable;
    std::uint8_t type = 0;
    std::vector<std::byte> payload;
};

}  // namespace p2p::transport

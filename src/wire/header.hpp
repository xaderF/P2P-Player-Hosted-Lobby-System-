#pragma once

// The 16-byte packet header (PLANNING.md §3). All fields are big-endian.
//
//   offset  size  field
//   0       2     magic     0x50 0x32 ("P2")
//   2       1     type
//   3       1     flags     see PacketFlag
//   4       2     seq       this packet's sequence number
//   6       2     ack       newest sequence number received from the peer
//   8       4     ack_bits  bit n set → packet (ack - 1 - n) was also received
//   12      4     salt      connection salt chosen by the connecting side
//                           (0 on connectionless packets)
//   16      ...   payload

#include <cstddef>
#include <cstdint>
#include <expected>

#include "wire/buffer.hpp"

namespace p2p::wire {

inline constexpr std::uint16_t kMagic = 0x5032;
inline constexpr std::size_t kHeaderSize = 16;

/// Whole-packet limit, chosen to stay under a typical 1500-byte MTU once
/// IP/UDP headers and tunnelling overhead (VPNs, PPPoE) are added.
inline constexpr std::size_t kMaxPacketSize = 1200;

namespace flag {
inline constexpr std::uint8_t kReliable = 1U << 0U;  ///< Payload starts with a u16 message id.
inline constexpr std::uint8_t kRelayed = 1U << 1U;   ///< Forwarded by the matchmaker relay.
inline constexpr std::uint8_t kConnectionless = 1U << 2U;  ///< Not part of a connection.
inline constexpr std::uint8_t kHasAck = 1U << 3U;          ///< ack/ack_bits are meaningful.
}  // namespace flag

struct PacketHeader {
    std::uint8_t type = 0;
    std::uint8_t flags = 0;
    std::uint16_t seq = 0;
    std::uint16_t ack = 0;
    std::uint32_t ack_bits = 0;
    std::uint32_t salt = 0;

    [[nodiscard]] constexpr bool has(std::uint8_t f) const noexcept { return (flags & f) != 0; }

    friend constexpr bool operator==(const PacketHeader&, const PacketHeader&) noexcept = default;
};

enum class HeaderError : std::uint8_t {
    TooShort,
    BadMagic,
};

void write_header(BufferWriter& out, const PacketHeader& header) noexcept;

/// Reads and validates a header. On success the reader is left at the
/// start of the payload.
std::expected<PacketHeader, HeaderError> read_header(BufferReader& in) noexcept;

}  // namespace p2p::wire

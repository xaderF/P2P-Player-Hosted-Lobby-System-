#pragma once

// Encode/decode for every protocol message.
//
// Decoding validates everything: lengths, enum values, ranges, printable
// text, and that the payload is consumed exactly. Anything a remote peer
// sends goes through here, so a malformed packet can never produce a
// half-valid message (this is the fuzzing target planned for Phase 8).

#include <cstddef>
#include <cstdint>
#include <expected>
#include <optional>
#include <span>
#include <string_view>
#include <vector>

#include "protocol/messages.hpp"

namespace p2p::protocol {

enum class DecodeError : std::uint8_t {
    UnknownType,   ///< Not a protocol message type.
    Malformed,     ///< Truncated, or trailing bytes.
    InvalidField,  ///< Decoded, but a field is out of range.
};

/// The packet type byte for a message.
[[nodiscard]] std::uint8_t type_of(const Message& message) noexcept;

/// Encodes a message's payload. Returns nullopt if the message is invalid
/// (the same rules decode() enforces), so nothing invalid is ever sent.
[[nodiscard]] std::optional<std::vector<std::byte>> encode(const Message& message);

[[nodiscard]] std::expected<Message, DecodeError> decode(std::uint8_t type,
                                                         std::span<const std::byte> payload);

/// Display names and chat may not contain control characters: they get
/// printed to terminals, where escape sequences would be an injection risk.
[[nodiscard]] bool is_printable(std::string_view text) noexcept;

/// 1..max printable bytes.
[[nodiscard]] bool is_valid_text(std::string_view text, std::size_t max) noexcept;

}  // namespace p2p::protocol

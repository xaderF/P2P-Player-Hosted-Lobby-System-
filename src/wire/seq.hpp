#pragma once

// 16-bit sequence numbers that wrap around (serial number arithmetic,
// RFC 1982). With 65,536 values, "a is newer than b" means a is less than
// half the range ahead of b, going forward and wrapping past 65535 to 0.

#include <cstdint>

namespace p2p::wire {

inline constexpr std::uint16_t kSeqHalfRange = 32768;

/// True if `a` is newer than `b`, allowing for wraparound.
/// Examples: (1, 0) → true; (0, 65535) → true; (65535, 0) → false.
constexpr bool seq_greater_than(std::uint16_t a, std::uint16_t b) noexcept {
    return ((a > b) && (a - b <= kSeqHalfRange)) || ((a < b) && (b - a > kSeqHalfRange));
}

constexpr bool seq_less_than(std::uint16_t a, std::uint16_t b) noexcept {
    return seq_greater_than(b, a);
}

/// Signed distance from `b` forward to `a`, in [-32768, 32767].
/// Example: seq_diff(2, 65534) == 4.
constexpr int seq_diff(std::uint16_t a, std::uint16_t b) noexcept {
    return static_cast<std::int16_t>(static_cast<std::uint16_t>(a - b));
}

}  // namespace p2p::wire

#pragma once

// Lobby password hashing.
//
// NOT a security measure: without encryption anyone on the path can replay
// the hash (see PLANNING.md §6). It only keeps the plaintext password off
// the wire and out of the matchmaker's memory.

#include <cstdint>
#include <string_view>

namespace p2p::protocol {

/// 32-bit FNV-1a of the password. Returns 0 for an empty password (meaning
/// "no password") and never returns 0 for a non-empty one.
[[nodiscard]] constexpr std::uint32_t password_hash(std::string_view password) noexcept {
    if (password.empty()) {
        return 0;
    }
    std::uint32_t hash = 2166136261U;
    for (const char c : password) {
        hash ^= static_cast<unsigned char>(c);
        hash *= 16777619U;
    }
    return hash == 0 ? 1 : hash;
}

}  // namespace p2p::protocol

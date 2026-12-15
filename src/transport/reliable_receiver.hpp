#pragma once

// Turns reliable messages that arrive in any order, possibly duplicated,
// into an in-order stream where each message is delivered exactly once.

#include <cstddef>
#include <cstdint>
#include <span>
#include <unordered_map>
#include <vector>

#include "transport/types.hpp"

namespace p2p::transport {

class ReliableReceiver {
  public:
    /// How far ahead of the next expected id a message may be buffered.
    /// The sender's in-flight limit must stay below this.
    static constexpr std::uint16_t kWindow = 256;

    enum class Result : std::uint8_t {
        Delivered,    ///< In order: delivered, plus any buffered messages it unblocked.
        Buffered,     ///< Early: held until the gap before it is filled.
        Duplicate,    ///< Already delivered or already buffered.
        OutOfWindow,  ///< Too far ahead: dropped (the sender will resend).
    };

    /// Accepts message `id`. Appends everything now deliverable to `out`.
    Result receive(std::uint16_t id, std::uint8_t type, std::span<const std::byte> payload,
                   std::vector<Delivery>& out);

    [[nodiscard]] std::uint16_t next_expected() const noexcept { return next_; }
    [[nodiscard]] std::size_t buffered() const noexcept { return buffer_.size(); }

  private:
    std::uint16_t next_ = 0;
    std::unordered_map<std::uint16_t, Delivery> buffer_;
};

}  // namespace p2p::transport

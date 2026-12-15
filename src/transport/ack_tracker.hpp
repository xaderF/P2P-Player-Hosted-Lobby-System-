#pragma once

// Receive-side record of which packet sequence numbers have arrived,
// encoded the way the header carries it: the newest seq (`ack`) plus a
// 32-bit bitfield for the 32 seqs before it.

#include <cstdint>

namespace p2p::transport {

class AckTracker {
  public:
    /// Records that packet `seq` arrived. Returns true the first time a seq
    /// is seen, and false for duplicates or packets too old to track
    /// (more than 32 behind the newest).
    bool record(std::uint16_t seq) noexcept;

    /// Whether any packet has been recorded yet (otherwise ack() is meaningless).
    [[nodiscard]] bool any() const noexcept { return any_; }
    [[nodiscard]] std::uint16_t ack() const noexcept { return latest_; }
    [[nodiscard]] std::uint32_t ack_bits() const noexcept { return bits_; }

  private:
    bool any_ = false;
    std::uint16_t latest_ = 0;
    std::uint32_t bits_ = 0;
};

}  // namespace p2p::transport

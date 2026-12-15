#include "transport/ack_tracker.hpp"

#include "wire/seq.hpp"

namespace p2p::transport {

namespace {

constexpr unsigned kWindow = 32;  // bits in ack_bits

}  // namespace

bool AckTracker::record(std::uint16_t seq) noexcept {
    if (!any_) {
        any_ = true;
        latest_ = seq;
        bits_ = 0;
        return true;
    }
    if (seq == latest_) {
        return false;
    }

    if (wire::seq_greater_than(seq, latest_)) {
        // Newer packet: slide the window forward. The old `latest_` becomes
        // bit (shift - 1); anything pushed past bit 31 is forgotten.
        const unsigned shift = static_cast<std::uint16_t>(seq - latest_);
        if (shift > kWindow) {
            bits_ = 0;
        } else {
            const std::uint32_t moved = (shift == kWindow) ? 0U : (bits_ << shift);
            bits_ = moved | (1U << (shift - 1U));
        }
        latest_ = seq;
        return true;
    }

    // Older packet: mark its bit if it is still inside the window.
    const unsigned back = static_cast<std::uint16_t>(latest_ - seq);
    if (back > kWindow) {
        return false;
    }
    const std::uint32_t mask = 1U << (back - 1U);
    if ((bits_ & mask) != 0) {
        return false;
    }
    bits_ |= mask;
    return true;
}

}  // namespace p2p::transport

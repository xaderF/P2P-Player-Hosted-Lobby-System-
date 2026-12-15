#include "transport/reliable_receiver.hpp"

#include "wire/seq.hpp"

namespace p2p::transport {

ReliableReceiver::Result ReliableReceiver::receive(std::uint16_t id, std::uint8_t type,
                                                   std::span<const std::byte> payload,
                                                   std::vector<Delivery>& out) {
    // Distance ahead of the next expected id, modulo 2^16.
    const auto ahead = static_cast<std::uint16_t>(id - next_);

    if (ahead == 0) {
        out.push_back(Delivery{Channel::Reliable, type, {payload.begin(), payload.end()}});
        ++next_;
        // Drain whatever this message unblocked.
        for (auto it = buffer_.find(next_); it != buffer_.end(); it = buffer_.find(next_)) {
            out.push_back(std::move(it->second));
            buffer_.erase(it);
            ++next_;
        }
        return Result::Delivered;
    }

    if (ahead >= wire::kSeqHalfRange) {
        return Result::Duplicate;  // behind next_: already delivered
    }
    if (ahead >= kWindow) {
        return Result::OutOfWindow;
    }

    const auto [it, inserted] = buffer_.try_emplace(
        id, Delivery{Channel::Reliable, type, {payload.begin(), payload.end()}});
    return inserted ? Result::Buffered : Result::Duplicate;
}

}  // namespace p2p::transport

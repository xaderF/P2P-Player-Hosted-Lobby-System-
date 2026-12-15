#include "transport/packet_io.hpp"

namespace p2p::transport {

void SocketIo::send(const platform::Address& to, std::span<const std::byte> data) {
    if (!socket_.send_to(to, data)) {
        ++send_errors_;
    }
}

std::optional<Received> SocketIo::receive(std::span<std::byte> buffer) {
    auto result = socket_.recv_from(buffer);
    if (!result) {
        // e.g. ECONNREFUSED surfaced from an earlier ICMP error. End this
        // receive batch; the next poll() wakeup tries again.
        ++receive_errors_;
        return std::nullopt;
    }
    if (!*result) {
        return std::nullopt;
    }
    return Received{(*result)->from, (*result)->size};
}

}  // namespace p2p::transport

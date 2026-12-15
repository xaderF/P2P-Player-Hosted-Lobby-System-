#pragma once

// A perfect, instantaneous in-memory "internet" for transport tests.
// Wrap a MemoryIo in a NetSim to make it imperfect.

#include <algorithm>
#include <cstddef>
#include <deque>
#include <optional>
#include <span>
#include <unordered_map>
#include <utility>
#include <vector>

#include "platform/address.hpp"
#include "transport/packet_io.hpp"

namespace p2p::test {

class MemoryNetwork {
  public:
    struct Datagram {
        platform::Address from;
        std::vector<std::byte> data;
    };

    void deliver(const platform::Address& from, const platform::Address& to,
                 std::span<const std::byte> data) {
        inboxes_[to].push_back(Datagram{from, {data.begin(), data.end()}});
    }

    std::optional<Datagram> take(const platform::Address& at) {
        auto it = inboxes_.find(at);
        if (it == inboxes_.end() || it->second.empty()) {
            return std::nullopt;
        }
        Datagram d = std::move(it->second.front());
        it->second.pop_front();
        return d;
    }

    /// Discards everything waiting for `at` (simulates a peer going silent).
    void clear(const platform::Address& at) { inboxes_.erase(at); }

  private:
    std::unordered_map<platform::Address, std::deque<Datagram>> inboxes_;
};

/// PacketIo bound to one address on a MemoryNetwork.
class MemoryIo final : public transport::PacketIo {
  public:
    MemoryIo(MemoryNetwork& network, platform::Address self) : network_{network}, self_{self} {}

    void send(const platform::Address& to, std::span<const std::byte> data) override {
        ++sent_;
        network_.deliver(self_, to, data);
    }

    std::optional<transport::Received> receive(std::span<std::byte> buffer) override {
        auto d = network_.take(self_);
        if (!d) {
            return std::nullopt;
        }
        const std::size_t n = std::min(d->data.size(), buffer.size());
        std::copy_n(d->data.begin(), n, buffer.begin());
        return transport::Received{d->from, n};
    }

    [[nodiscard]] const platform::Address& address() const noexcept { return self_; }
    [[nodiscard]] std::size_t sent() const noexcept { return sent_; }

  private:
    MemoryNetwork& network_;
    platform::Address self_;
    std::size_t sent_ = 0;
};

/// Byte helpers for tests.
inline std::vector<std::byte> bytes(std::initializer_list<int> values) {
    std::vector<std::byte> out;
    out.reserve(values.size());
    for (int v : values) {
        out.push_back(static_cast<std::byte>(v));
    }
    return out;
}

inline std::vector<std::byte> bytes_of(std::string_view text) {
    const auto span = std::as_bytes(std::span{text.data(), text.size()});
    return {span.begin(), span.end()};
}

inline std::string string_of(std::span<const std::byte> data) {
    std::string out;
    out.reserve(data.size());
    for (auto b : data) {
        out.push_back(std::to_integer<char>(b));
    }
    return out;
}

}  // namespace p2p::test

#pragma once

// A perfect, instantaneous in-memory "internet" for transport tests.
// Wrap a MemoryIo in a NetSim to make it imperfect.

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <deque>
#include <functional>
#include <map>
#include <optional>
#include <set>
#include <span>
#include <unordered_map>
#include <utility>
#include <vector>

#include "platform/address.hpp"
#include "transport/packet_io.hpp"

namespace p2p::test {

/// How a simulated home router maps and filters UDP (RFC 4787 terms).
enum class NatType : std::uint8_t {
    /// Endpoint-independent mapping, address-and-port-dependent filtering:
    /// one public port per private socket, and only peers it has sent to
    /// may send back. The common home-router case; hole punching works.
    PortRestrictedCone,
    /// A new public port for every destination. Carrier NATs and many
    /// hotspots; hole punching fails, so the relay is needed.
    Symmetric,
    /// Symmetric mapping but endpoint-independent filtering: anyone may
    /// send to any of its public ports. A peer's probes get in, but our
    /// answers leave from a port the peer never heard of, so a path that
    /// looks open from this side only works one way.
    SymmetricOpenFiltering,
};

class MemoryNetwork {
  public:
    struct Datagram {
        platform::Address from;
        std::vector<std::byte> data;
    };

    struct NatStats {
        std::uint64_t translated = 0;  ///< Outbound packets given a public source.
        std::uint64_t filtered = 0;    ///< Inbound packets dropped (no permission).
        std::uint64_t unroutable = 0;  ///< To a private address on another LAN, or hairpin.
    };

    /// Puts a router with public IP `public_ip` in front of a LAN. Hosts are
    /// added to it with put_behind_nat(). No hairpinning: a host can't reach
    /// a LAN neighbour through the router's public address, only directly.
    std::size_t add_nat(std::uint32_t public_ip, NatType type) {
        nats_.push_back(Nat{.public_ip = public_ip, .type = type});
        return nats_.size() - 1;
    }

    void put_behind_nat(const platform::Address& host, std::size_t nat) { behind_[host] = nat; }

    /// Returns true to lose a datagram. Sees the sender's own (private)
    /// address, before any NAT, and the destination it addressed.
    using DropFn = std::function<bool(const platform::Address& from, const platform::Address& to,
                                      std::span<const std::byte> data)>;
    void set_drop(DropFn drop) { drop_ = std::move(drop); }

    void deliver(platform::Address from, platform::Address to, std::span<const std::byte> data) {
        if (drop_ && drop_(from, to, data)) {
            ++dropped_;
            return;
        }
        const auto src_nat = nat_of(from);
        const auto dst_nat = nat_of(to);

        if (src_nat) {
            Nat& nat = nats_[*src_nat];
            if (dst_nat == src_nat) {
                push(from, to, data);  // same LAN: straight across the switch
                return;
            }
            if (dst_nat || to.ip() == nat.public_ip) {
                ++nat_stats_.unroutable;  // another LAN's private address, or hairpin
                return;
            }
            from = nat.map(from, to);
            nat.permits[from].insert(to);
            ++nat_stats_.translated;
        } else if (dst_nat) {
            ++nat_stats_.unroutable;  // the internet can't route to a private address
            return;
        }

        // Arriving at a router's public address: translate back, if allowed.
        for (Nat& nat : nats_) {
            if (nat.public_ip != to.ip()) {
                continue;
            }
            const auto inside = nat.reverse.find(to);
            const auto permit = nat.permits.find(to);
            const bool open = nat.type == NatType::SymmetricOpenFiltering;
            if (inside == nat.reverse.end() ||
                (!open && (permit == nat.permits.end() || !permit->second.contains(from)))) {
                ++nat_stats_.filtered;
                return;
            }
            to = inside->second;
            break;
        }
        push(from, to, data);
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

    [[nodiscard]] const NatStats& nat_stats() const noexcept { return nat_stats_; }
    /// Datagrams lost to the drop function.
    [[nodiscard]] std::uint64_t dropped() const noexcept { return dropped_; }

  private:
    struct Nat {
        std::uint32_t public_ip = 0;
        NatType type = NatType::PortRestrictedCone;
        std::uint16_t next_port = 40000;
        /// (private source, destination or any) → public address.
        std::map<std::pair<platform::Address, platform::Address>, platform::Address> mappings{};
        std::unordered_map<platform::Address, platform::Address> reverse{};  ///< public → private
        /// Public address → remote addresses it has sent to (may send back).
        std::unordered_map<platform::Address, std::set<platform::Address>> permits{};

        platform::Address map(const platform::Address& inside, const platform::Address& dest) {
            // Cone: one mapping per private socket. Symmetric: one per destination.
            const bool symmetric =
                type == NatType::Symmetric || type == NatType::SymmetricOpenFiltering;
            const auto key = std::pair{inside, symmetric ? dest : platform::Address{}};
            const auto it = mappings.find(key);
            if (it != mappings.end()) {
                return it->second;
            }
            const platform::Address outside{public_ip, next_port++};
            mappings.emplace(key, outside);
            reverse.emplace(outside, inside);
            return outside;
        }
    };

    std::optional<std::size_t> nat_of(const platform::Address& a) const {
        const auto it = behind_.find(a);
        return it == behind_.end() ? std::nullopt : std::optional{it->second};
    }

    void push(const platform::Address& from, const platform::Address& to,
              std::span<const std::byte> data) {
        inboxes_[to].push_back(Datagram{from, {data.begin(), data.end()}});
    }

    std::unordered_map<platform::Address, std::deque<Datagram>> inboxes_;
    std::vector<Nat> nats_;
    std::unordered_map<platform::Address, std::size_t> behind_;
    NatStats nat_stats_;
    DropFn drop_;
    std::uint64_t dropped_ = 0;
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

#include "transport/endpoint.hpp"

#include <algorithm>
#include <array>
#include <limits>
#include <utility>

#include "wire/buffer.hpp"
#include "wire/header.hpp"

namespace p2p::transport {

Endpoint::Endpoint(PacketIo& io, EndpointConfig config)
    : io_{io},
      config_{config},
      rng_{config.salt_seed != 0 ? config.salt_seed : std::random_device{}()} {}

bool Endpoint::connect(const platform::Address& peer, platform::TimePoint now) {
    if (connections_.contains(peer) || connections_.size() >= config_.max_connections) {
        return false;
    }
    add_connection(peer, ConnectionState::Connecting, now, next_salt());
    return true;
}

void Endpoint::disconnect(const platform::Address& peer, platform::TimePoint now) {
    const auto it = connections_.find(peer);
    if (it == connections_.end()) {
        return;
    }
    it->second->close(now);
    connections_.erase(it);
}

bool Endpoint::send(const platform::Address& peer, Channel channel, std::uint8_t type,
                    std::span<const std::byte> payload, platform::TimePoint now) {
    const auto it = connections_.find(peer);
    if (it == connections_.end()) {
        return false;
    }
    Connection& conn = *it->second;
    return channel == Channel::Reliable ? conn.queue_reliable(type, payload)
                                        : conn.send_unreliable(type, payload, now);
}

bool Endpoint::send_raw(const platform::Address& to, std::uint8_t type,
                        std::span<const std::byte> payload) {
    if (type < kFirstUserType || payload.size() > kMaxRawPayloadSize) {
        return false;
    }
    std::array<std::byte, wire::kMaxPacketSize> buffer{};
    wire::BufferWriter writer{buffer};
    wire::write_header(writer,
                       wire::PacketHeader{.type = type, .flags = wire::flag::kConnectionless});
    writer.write_bytes(payload);
    io_.send(to, writer.written());
    return true;
}

void Endpoint::receive_all(platform::TimePoint now) {
    io_.update(now);

    // One spare byte so an oversize datagram is detectable, not silently
    // truncated to a "valid" size.
    std::array<std::byte, wire::kMaxPacketSize + 1> buffer{};

    while (const auto got = io_.receive(buffer)) {
        if (got->size > wire::kMaxPacketSize) {
            ++stats_.oversize_packets;
            continue;
        }
        wire::BufferReader reader{std::span{buffer}.first(got->size)};
        const auto header = wire::read_header(reader);
        if (!header) {
            ++stats_.invalid_packets;
            continue;
        }
        const auto body = reader.read_remaining();

        if (header->has(wire::flag::kConnectionless)) {
            if (raw_handler_) {
                raw_handler_(got->from, header->type, body);
            } else {
                events_.emplace_back(
                    event::RawPacket{got->from, header->type, {body.begin(), body.end()}});
            }
            continue;
        }

        auto it = connections_.find(got->from);
        const bool is_hello = header->type == std::to_underlying(ControlType::Hello);

        // A Hello with a new salt from a peer we already know means it
        // restarted (or its NAT reused the mapping) before the old
        // connection timed out, or that someone forged the peer's address.
        // Only a quiet connection is replaced: a live peer would have been
        // heard from recently, and forged Hellos can't fake that.
        if (it != connections_.end() && is_hello && config_.accept_incoming && header->salt != 0 &&
            header->salt != it->second->salt()) {
            if (now - it->second->last_heard() < config_.replace_after_quiet) {
                ++stats_.replace_refused;
                continue;
            }
            events_.emplace_back(event::Disconnected{got->from, CloseReason::Replaced});
            connections_.erase(it);
            it = connections_.end();
            ++stats_.replaced;
        }

        if (it == connections_.end()) {
            if (!is_hello || header->salt == 0 || !config_.accept_incoming ||
                connections_.size() >= config_.max_connections ||
                (accept_filter_ && !accept_filter_(got->from))) {
                ++stats_.unknown_senders;
                continue;
            }
            add_connection(got->from, ConnectionState::Connected, now, header->salt);
            events_.emplace_back(event::Connected{got->from});
            it = connections_.find(got->from);
        }

        Connection& conn = *it->second;
        const auto before = conn.state();
        deliveries_.clear();
        conn.on_packet(*header, body, now, deliveries_);
        const auto after = conn.state();

        // Order matters to the application: Connected, then messages, then
        // Disconnected.
        if (before == ConnectionState::Connecting && after != ConnectionState::Connecting) {
            events_.emplace_back(event::Connected{got->from});
        }
        for (auto& d : deliveries_) {
            events_.emplace_back(
                event::Message{got->from, d.channel, d.type, std::move(d.payload)});
        }
        if (after == ConnectionState::Closed) {
            events_.emplace_back(event::Disconnected{got->from, conn.close_reason()});
            connections_.erase(it);
        }
    }
}

void Endpoint::update(platform::TimePoint now) {
    for (auto it = connections_.begin(); it != connections_.end();) {
        Connection& conn = *it->second;
        conn.update(now);
        if (conn.state() == ConnectionState::Closed) {
            events_.emplace_back(event::Disconnected{it->first, conn.close_reason()});
            it = connections_.erase(it);
        } else {
            ++it;
        }
    }
    io_.update(now);
}

platform::TimePoint Endpoint::next_deadline() const {
    auto deadline = io_.next_deadline();
    for (const auto& [peer, conn] : connections_) {
        deadline = std::min(deadline, conn->next_deadline());
    }
    return deadline;
}

std::vector<Event> Endpoint::drain_events() {
    return std::exchange(events_, {});
}

const Connection* Endpoint::connection(const platform::Address& peer) const {
    const auto it = connections_.find(peer);
    return it == connections_.end() ? nullptr : it->second.get();
}

Connection& Endpoint::add_connection(const platform::Address& peer, ConnectionState initial,
                                     platform::TimePoint now, std::uint32_t salt) {
    auto send = [this, peer](std::span<const std::byte> data) { io_.send(peer, data); };
    auto conn =
        std::make_unique<Connection>(peer, initial, config_.connection, std::move(send), now, salt);
    auto& ref = *conn;
    connections_.emplace(peer, std::move(conn));
    return ref;
}

std::uint32_t Endpoint::next_salt() {
    std::uniform_int_distribution<std::uint32_t> dist{1, std::numeric_limits<std::uint32_t>::max()};
    return dist(rng_);  // never 0: 0 marks connectionless packets
}

}  // namespace p2p::transport

#include "transport/endpoint.hpp"

#include <array>
#include <utility>

#include "wire/buffer.hpp"
#include "wire/header.hpp"

namespace p2p::transport {

Endpoint::Endpoint(PacketIo& io, EndpointConfig config) : io_{io}, config_{config} {}

bool Endpoint::connect(const platform::Address& peer, platform::TimePoint now) {
    if (connections_.contains(peer) || connections_.size() >= config_.max_connections) {
        return false;
    }
    add_connection(peer, ConnectionState::Connecting, now);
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
            events_.emplace_back(
                event::RawPacket{got->from, header->type, {body.begin(), body.end()}});
            continue;
        }

        auto it = connections_.find(got->from);
        if (it == connections_.end()) {
            const bool is_hello = header->type == std::to_underlying(ControlType::Hello);
            if (!is_hello || !config_.accept_incoming ||
                connections_.size() >= config_.max_connections) {
                ++stats_.unknown_senders;
                continue;
            }
            add_connection(got->from, ConnectionState::Connected, now);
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

std::vector<Event> Endpoint::drain_events() {
    return std::exchange(events_, {});
}

const Connection* Endpoint::connection(const platform::Address& peer) const {
    const auto it = connections_.find(peer);
    return it == connections_.end() ? nullptr : it->second.get();
}

Connection& Endpoint::add_connection(const platform::Address& peer, ConnectionState initial,
                                     platform::TimePoint now) {
    auto send = [this, peer](std::span<const std::byte> data) { io_.send(peer, data); };
    auto conn =
        std::make_unique<Connection>(peer, initial, config_.connection, std::move(send), now);
    auto& ref = *conn;
    connections_.emplace(peer, std::move(conn));
    return ref;
}

}  // namespace p2p::transport

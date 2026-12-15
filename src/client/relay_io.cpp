#include "client/relay_io.hpp"

#include <algorithm>
#include <array>
#include <utility>
#include <variant>

#include "protocol/codec.hpp"
#include "protocol/messages.hpp"
#include "wire/buffer.hpp"
#include "wire/header.hpp"

namespace p2p::client {

namespace {

constexpr auto kRelayType = std::to_underlying(protocol::MessageType::Relay);

}  // namespace

void RelayIo::set_relayed(const platform::Address& peer, bool relayed) {
    if (relayed && matchmaker_) {
        relayed_.insert(peer);
    } else {
        relayed_.erase(peer);
    }
}

void RelayIo::send(const platform::Address& to, std::span<const std::byte> data) {
    if (!matchmaker_ || !relayed_.contains(to)) {
        inner_.send(to, data);
        return;
    }
    const auto payload =
        protocol::encode(protocol::RelayPacket{.peer = to, .packet = {data.begin(), data.end()}});
    if (!payload) {
        return;  // too big to wrap (can't happen: connections leave room for it)
    }
    std::array<std::byte, wire::kMaxPacketSize> buffer{};
    wire::BufferWriter writer{buffer};
    wire::write_header(writer, wire::PacketHeader{
                                   .type = kRelayType,
                                   .flags = wire::flag::kConnectionless | wire::flag::kRelayed,
                               });
    writer.write_bytes(*payload);
    if (writer.ok()) {
        ++out_;
        inner_.send(*matchmaker_, writer.written());
    }
}

std::optional<transport::Received> RelayIo::receive(std::span<std::byte> buffer) {
    auto got = inner_.receive(buffer);
    if (!got || !matchmaker_ || got->from != *matchmaker_) {
        return got;
    }

    // From the matchmaker: unwrap it if it's a relay envelope.
    wire::BufferReader reader{buffer.first(got->size)};
    const auto header = wire::read_header(reader);
    if (!header || header->type != kRelayType || !header->has(wire::flag::kConnectionless)) {
        return got;  // ordinary matchmaker traffic
    }
    const auto decoded = protocol::decode(kRelayType, reader.read_remaining());
    if (!decoded) {
        return transport::Received{*matchmaker_, 0};  // garbage: hand up an empty (invalid) packet
    }
    const auto& relayed = std::get<protocol::RelayPacket>(*decoded);
    // The peer relays to us, so we relay back to it.
    relayed_.insert(relayed.peer);
    ++in_;
    // Safe to overwrite `buffer`: the packet was copied out by decode.
    const std::size_t n = std::min(relayed.packet.size(), buffer.size());
    std::copy_n(relayed.packet.begin(), n, buffer.begin());
    return transport::Received{relayed.peer, n};
}

}  // namespace p2p::client

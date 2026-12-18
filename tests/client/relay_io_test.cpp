// RelayIo: wraps packets for relayed peers, unwraps what the matchmaker
// forwards, and leaves everything else alone.

#include "client/relay_io.hpp"

#include <gtest/gtest.h>

#include <array>

#include "protocol/codec.hpp"
#include "support/memory_network.hpp"
#include "wire/header.hpp"

namespace p2p::client {
namespace {

using platform::Address;

constexpr Address kSelf = Address::from_octets(198, 51, 100, 1, 7777);
constexpr Address kMatchmaker = Address::from_octets(203, 0, 113, 100, 9000);
constexpr Address kPeer = Address::from_octets(203, 0, 113, 9, 40000);

/// A plausible connection packet: a header and a short body.
std::vector<std::byte> packet(std::uint8_t body) {
    std::array<std::byte, wire::kHeaderSize + 1> buf{};
    wire::BufferWriter w{buf};
    wire::write_header(w, wire::PacketHeader{.type = 0x01, .salt = 7});
    w.write_u8(body);
    return {w.written().begin(), w.written().end()};
}

/// What the matchmaker would send us: a RELAY envelope from `from`.
std::vector<std::byte> envelope_from(const Address& from, std::span<const std::byte> inner) {
    const auto payload = protocol::encode(
        protocol::RelayPacket{.peer = from, .packet = {inner.begin(), inner.end()}});
    EXPECT_TRUE(payload.has_value());
    std::vector<std::byte> out(wire::kHeaderSize + payload->size());
    wire::BufferWriter w{out};
    wire::write_header(
        w, wire::PacketHeader{.type = std::to_underlying(protocol::MessageType::Relay),
                              .flags = wire::flag::kConnectionless | wire::flag::kRelayed});
    w.write_bytes(*payload);
    return out;
}

class RelayIoTest : public ::testing::Test {
  protected:
    test::MemoryNetwork net;
    test::MemoryIo inner{net, kSelf};
    RelayIo relay{inner, kMatchmaker};
};

TEST_F(RelayIoTest, DirectPeersAreUntouched) {
    relay.send(kPeer, packet(1));
    const auto d = net.take(kPeer);
    ASSERT_TRUE(d.has_value());
    EXPECT_EQ(d->data, packet(1));
    EXPECT_EQ(relay.packets_relayed_out(), 0U);
}

TEST_F(RelayIoTest, ProbesToARelayedPeerTakeTheRealPath) {
    // Regression: a PUNCH relayed through the matchmaker arrived "from" the
    // peer and proved a direct path that didn't exist.
    relay.set_relayed(kPeer, true);
    std::array<std::byte, wire::kHeaderSize + 1> buf{};
    wire::BufferWriter w{buf};
    wire::write_header(w,
                       wire::PacketHeader{.type = std::to_underlying(protocol::MessageType::Punch),
                                          .flags = wire::flag::kConnectionless});
    w.write_u8(0);
    relay.send(kPeer, w.written());
    EXPECT_TRUE(net.take(kPeer).has_value());
    EXPECT_FALSE(net.take(kMatchmaker).has_value());
    EXPECT_EQ(relay.packets_relayed_out(), 0U);
}

TEST_F(RelayIoTest, AProvenDirectPathSurvivesLateRelayedPackets) {
    relay.set_relayed(kPeer, true);
    relay.set_direct(kPeer);
    EXPECT_FALSE(relay.is_relayed(kPeer));

    // The peer hasn't switched yet: its packets still come relayed...
    const auto env = envelope_from(kPeer, packet(3));
    net.deliver(kMatchmaker, kSelf, env);
    std::array<std::byte, wire::kMaxPacketSize> buf{};
    const auto got = relay.receive(buf);
    ASSERT_TRUE(got.has_value());
    EXPECT_EQ(got->from, kPeer);
    // ...but we keep sending directly.
    EXPECT_FALSE(relay.is_relayed(kPeer));
    relay.send(kPeer, packet(4));
    EXPECT_TRUE(net.take(kPeer).has_value());

    // A new connection from that address starts over.
    relay.set_relayed(kPeer, false);
    net.deliver(kMatchmaker, kSelf, env);
    ASSERT_TRUE(relay.receive(buf).has_value());
    EXPECT_TRUE(relay.is_relayed(kPeer));
}

TEST_F(RelayIoTest, RelayedPeersGoThroughTheMatchmakerInAnEnvelope) {
    relay.set_relayed(kPeer, true);
    relay.send(kPeer, packet(2));
    EXPECT_FALSE(net.take(kPeer).has_value());

    const auto d = net.take(kMatchmaker);
    ASSERT_TRUE(d.has_value());
    wire::BufferReader r{d->data};
    const auto header = wire::read_header(r);
    ASSERT_TRUE(header.has_value());
    EXPECT_TRUE(header->has(wire::flag::kConnectionless));
    EXPECT_TRUE(header->has(wire::flag::kRelayed));
    const auto m = protocol::decode(header->type, r.read_remaining());
    ASSERT_TRUE(m.has_value());
    const auto& env = std::get<protocol::RelayPacket>(*m);
    EXPECT_EQ(env.peer, kPeer);  // destination, for the matchmaker
    EXPECT_EQ(env.packet, packet(2));
    EXPECT_EQ(relay.packets_relayed_out(), 1U);
}

TEST_F(RelayIoTest, ForwardedPacketsLookLikeTheyCameFromThePeer) {
    net.deliver(kMatchmaker, kSelf, envelope_from(kPeer, packet(3)));
    std::array<std::byte, wire::kMaxPacketSize + 1> buf{};
    const auto got = relay.receive(buf);
    ASSERT_TRUE(got.has_value());
    EXPECT_EQ(got->from, kPeer);
    EXPECT_TRUE(std::ranges::equal(std::span{buf}.first(got->size), packet(3)));
    // The peer chose the relay, so replies go back the same way.
    EXPECT_TRUE(relay.is_relayed(kPeer));
    EXPECT_EQ(relay.packets_relayed_in(), 1U);
}

TEST_F(RelayIoTest, OrdinaryMatchmakerTrafficPassesThrough) {
    const auto reply =
        protocol::encode(protocol::LobbyCreated{.request_id = 1, .lobby_id = 5, .token = 7});
    std::vector<std::byte> raw(wire::kHeaderSize + reply->size());
    wire::BufferWriter w{raw};
    wire::write_header(
        w, wire::PacketHeader{.type = std::to_underlying(protocol::MessageType::LobbyCreated),
                              .flags = wire::flag::kConnectionless});
    w.write_bytes(*reply);
    net.deliver(kMatchmaker, kSelf, raw);

    std::array<std::byte, wire::kMaxPacketSize + 1> buf{};
    const auto got = relay.receive(buf);
    ASSERT_TRUE(got.has_value());
    EXPECT_EQ(got->from, kMatchmaker);
    EXPECT_EQ(got->size, raw.size());
}

TEST_F(RelayIoTest, RelayEnvelopesFromAnyoneButTheMatchmakerAreNotUnwrapped) {
    const auto env = envelope_from(kPeer, packet(4));
    net.deliver(kPeer, kSelf, env);  // a peer can't pretend to be the relay
    std::array<std::byte, wire::kMaxPacketSize + 1> buf{};
    const auto got = relay.receive(buf);
    ASSERT_TRUE(got.has_value());
    EXPECT_EQ(got->from, kPeer);
    EXPECT_EQ(got->size, env.size());
    EXPECT_FALSE(relay.is_relayed(kPeer));
}

TEST_F(RelayIoTest, WithoutAMatchmakerNothingIsRelayed) {
    RelayIo off{inner, std::nullopt};
    off.set_relayed(kPeer, true);
    EXPECT_FALSE(off.can_relay());
    EXPECT_FALSE(off.is_relayed(kPeer));
    off.send(kPeer, packet(5));
    EXPECT_TRUE(net.take(kPeer).has_value());
}

TEST_F(RelayIoTest, SwitchingBackToDirect) {
    relay.set_relayed(kPeer, true);
    relay.set_relayed(kPeer, false);
    relay.send(kPeer, packet(6));
    EXPECT_TRUE(net.take(kPeer).has_value());
}

}  // namespace
}  // namespace p2p::client

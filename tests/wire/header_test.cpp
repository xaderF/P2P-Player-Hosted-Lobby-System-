#include "wire/header.hpp"

#include <gtest/gtest.h>

#include <array>

#include "support/memory_network.hpp"

namespace p2p::wire {
namespace {

using test::bytes;

TEST(PacketHeader, EncodesExactLayout) {
    const PacketHeader h{
        .type = 0x42,
        .flags = flag::kReliable | flag::kHasAck,
        .seq = 0x0102,
        .ack = 0x0304,
        .ack_bits = 0xA0B0C0D0,
        .salt = 0x11223344,
        .ack_delay = 0x5566,
    };
    std::array<std::byte, kHeaderSize> buf{};
    BufferWriter w{buf};
    write_header(w, h);
    ASSERT_TRUE(w.ok());
    ASSERT_EQ(w.size(), kHeaderSize);

    const auto expected = bytes({
        0x50, 0x33,              // magic
        0x42,                    // type
        0x09,                    // flags: reliable | has_ack
        0x01, 0x02,              // seq
        0x03, 0x04,              // ack
        0xA0, 0xB0, 0xC0, 0xD0,  // ack_bits
        0x11, 0x22, 0x33, 0x44,  // salt
        0x55, 0x66,              // ack_delay
    });
    EXPECT_TRUE(std::ranges::equal(w.written(), expected));
}

TEST(PacketHeader, RoundTripsAndLeavesReaderAtPayload) {
    const PacketHeader h{
        .type = 0x10, .flags = flag::kConnectionless, .seq = 65535, .ack = 0, .ack_bits = 1};
    std::array<std::byte, kHeaderSize + 3> buf{};
    BufferWriter w{buf};
    write_header(w, h);
    w.write_bytes(bytes({'a', 'b', 'c'}));
    ASSERT_TRUE(w.ok());

    BufferReader r{w.written()};
    const auto decoded = read_header(r);
    ASSERT_TRUE(decoded.has_value());
    EXPECT_EQ(*decoded, h);
    EXPECT_TRUE(decoded->has(flag::kConnectionless));
    EXPECT_FALSE(decoded->has(flag::kReliable));
    EXPECT_EQ(test::string_of(r.read_remaining()), "abc");
}

TEST(PacketHeader, RejectsShortPackets) {
    const auto data = bytes({0x50, 0x33, 0x10, 0x00, 0x00});
    BufferReader r{data};
    const auto decoded = read_header(r);
    ASSERT_FALSE(decoded.has_value());
    EXPECT_EQ(decoded.error(), HeaderError::TooShort);
}

TEST(PacketHeader, RejectsBadMagic) {
    // The previous wire format ("P2", 16-byte header) is refused outright.
    auto data = bytes({0x50, 0x32, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0});
    BufferReader r{data};
    const auto decoded = read_header(r);
    ASSERT_FALSE(decoded.has_value());
    EXPECT_EQ(decoded.error(), HeaderError::BadMagic);
}

TEST(PacketHeader, MaxPacketLeavesRoomForPayload) {
    static_assert(kMaxPacketSize > kHeaderSize);
    static_assert(kMaxPacketSize <= 1200, "stay well under a 1500-byte MTU");
}

}  // namespace
}  // namespace p2p::wire

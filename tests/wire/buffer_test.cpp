#include "wire/buffer.hpp"

#include <gtest/gtest.h>

#include <array>
#include <limits>
#include <string>

#include "support/memory_network.hpp"

namespace p2p::wire {
namespace {

using test::bytes;

TEST(BufferWriter, WritesBigEndian) {
    std::array<std::byte, 11> buf{};
    BufferWriter w{buf};
    w.write_u8(0xAB);
    w.write_u16(0x1234);
    w.write_u32(0xDEADBEEF);
    w.write_i16(-2);  // 0xFFFE
    w.write_bytes(bytes({0x01, 0x02}));

    ASSERT_TRUE(w.ok());
    EXPECT_EQ(w.size(), 11U);
    EXPECT_EQ(w.remaining(), 0U);
    const auto expected = bytes({0xAB, 0x12, 0x34, 0xDE, 0xAD, 0xBE, 0xEF, 0xFF, 0xFE, 0x01, 0x02});
    EXPECT_TRUE(std::ranges::equal(w.written(), expected));
}

TEST(BufferWriter, OverflowFailsWithoutWritingOutOfBounds) {
    std::array<std::byte, 4> storage{};
    storage.fill(std::byte{0xCC});
    BufferWriter w{std::span{storage}.first(3)};

    w.write_u16(0x0102);
    ASSERT_TRUE(w.ok());
    w.write_u16(0x0304);  // needs 2, only 1 left
    EXPECT_FALSE(w.ok());
    EXPECT_EQ(w.size(), 2U) << "a failed write must not advance";
    EXPECT_EQ(storage[2], std::byte{0xCC});
    EXPECT_EQ(storage[3], std::byte{0xCC});
}

TEST(BufferWriter, FailureIsSticky) {
    std::array<std::byte, 4> buf{};
    BufferWriter w{buf};
    w.write_u32(1);
    w.write_u8(2);  // fails
    ASSERT_FALSE(w.ok());

    BufferWriter fresh{buf};
    fresh.write_u8(9);
    fresh.write_bytes(std::array<std::byte, 10>{});  // fails
    fresh.write_u8(1);                               // would fit, but the buffer already failed
    EXPECT_FALSE(fresh.ok());
    EXPECT_EQ(fresh.size(), 1U);
}

TEST(BufferWriter, StringIsLengthPrefixed) {
    std::array<std::byte, 8> buf{};
    BufferWriter w{buf};
    w.write_string("hey");
    ASSERT_TRUE(w.ok());
    EXPECT_TRUE(std::ranges::equal(w.written(), bytes({3, 'h', 'e', 'y'})));
}

TEST(BufferWriter, StringLongerThan255Fails) {
    std::array<std::byte, 512> buf{};
    BufferWriter w{buf};
    w.write_string(std::string(255, 'x'));
    EXPECT_TRUE(w.ok());
    w.write_string(std::string(256, 'x'));
    EXPECT_FALSE(w.ok());
}

TEST(BufferWriter, StringThatDoesNotFitLeavesNoDanglingPrefix) {
    std::array<std::byte, 3> buf{};
    BufferWriter w{buf};
    w.write_string("abc");  // needs 4
    EXPECT_FALSE(w.ok());
    EXPECT_EQ(w.size(), 0U);
}

TEST(BufferReader, RoundTripsEveryType) {
    std::array<std::byte, 64> buf{};
    BufferWriter w{buf};
    w.write_u8(std::numeric_limits<std::uint8_t>::max());
    w.write_u16(std::numeric_limits<std::uint16_t>::max());
    w.write_u32(std::numeric_limits<std::uint32_t>::max());
    w.write_i16(std::numeric_limits<std::int16_t>::min());
    w.write_i16(std::numeric_limits<std::int16_t>::max());
    w.write_string("");
    w.write_string("lobby");
    w.write_bytes(bytes({7, 8, 9}));
    ASSERT_TRUE(w.ok());

    BufferReader r{w.written()};
    EXPECT_EQ(r.read_u8(), 0xFF);
    EXPECT_EQ(r.read_u16(), 0xFFFF);
    EXPECT_EQ(r.read_u32(), 0xFFFFFFFFU);
    EXPECT_EQ(r.read_i16(), std::numeric_limits<std::int16_t>::min());
    EXPECT_EQ(r.read_i16(), std::numeric_limits<std::int16_t>::max());
    EXPECT_EQ(r.read_string(), "");
    EXPECT_EQ(r.read_string(), "lobby");
    EXPECT_TRUE(std::ranges::equal(r.read_bytes(3), bytes({7, 8, 9})));
    EXPECT_TRUE(r.done());
}

TEST(BufferReader, ReadPastEndFailsAndReturnsZero) {
    const auto data = bytes({0x12});
    BufferReader r{data};
    EXPECT_EQ(r.read_u16(), 0);
    EXPECT_FALSE(r.ok());
    EXPECT_EQ(r.position(), 0U) << "a failed read must not advance";
}

TEST(BufferReader, FailureIsSticky) {
    const auto data = bytes({0x01, 0x02, 0x03, 0x04});
    BufferReader r{data};
    EXPECT_EQ(r.read_u8(), 1);
    EXPECT_EQ(r.read_u32(), 0U);  // fails: only 3 left
    EXPECT_EQ(r.read_u8(), 0) << "reads after a failure return zero even if bytes remain";
    EXPECT_TRUE(r.read_remaining().empty());
    EXPECT_FALSE(r.ok());
    EXPECT_FALSE(r.done());
}

TEST(BufferReader, StringWithLengthPastEndFails) {
    const auto data = bytes({10, 'a', 'b'});  // claims 10 bytes, has 2
    BufferReader r{data};
    EXPECT_EQ(r.read_string(), "");
    EXPECT_FALSE(r.ok());
}

TEST(BufferReader, ReadBytesIsAViewNotACopy) {
    const auto data = bytes({1, 2, 3, 4});
    BufferReader r{data};
    r.read_u8();
    const auto view = r.read_bytes(2);
    EXPECT_EQ(view.data(), data.data() + 1);
    EXPECT_EQ(r.read_remaining().size(), 1U);
    EXPECT_TRUE(r.done());
}

TEST(BufferReader, DoneRequiresEverythingConsumed) {
    const auto data = bytes({1, 2});
    BufferReader r{data};
    r.read_u8();
    EXPECT_TRUE(r.ok());
    EXPECT_FALSE(r.done());
}

}  // namespace
}  // namespace p2p::wire

#include "transport/ack_tracker.hpp"

#include <gtest/gtest.h>

namespace p2p::transport {
namespace {

TEST(AckTracker, EmptyUntilFirstPacket) {
    const AckTracker t;
    EXPECT_FALSE(t.any());
}

TEST(AckTracker, FirstPacketSetsAckWithNoBits) {
    AckTracker t;
    EXPECT_TRUE(t.record(100));
    EXPECT_TRUE(t.any());
    EXPECT_EQ(t.ack(), 100);
    EXPECT_EQ(t.ack_bits(), 0U);
}

TEST(AckTracker, InOrderPacketsFillLowBits) {
    AckTracker t;
    for (std::uint16_t s = 0; s <= 3; ++s) {
        EXPECT_TRUE(t.record(s));
    }
    EXPECT_EQ(t.ack(), 3);
    // Bits 0,1,2 = seqs 2,1,0.
    EXPECT_EQ(t.ack_bits(), 0b111U);
}

TEST(AckTracker, GapLeavesAHole) {
    AckTracker t;
    t.record(10);
    t.record(12);  // 11 missing
    EXPECT_EQ(t.ack(), 12);
    EXPECT_EQ(t.ack_bits(), 0b10U);  // bit0 = 11 (missing), bit1 = 10

    EXPECT_TRUE(t.record(11));  // late arrival fills the hole
    EXPECT_EQ(t.ack(), 12);
    EXPECT_EQ(t.ack_bits(), 0b11U);
}

TEST(AckTracker, DuplicatesAreReported) {
    AckTracker t;
    t.record(5);
    t.record(6);
    EXPECT_FALSE(t.record(6));  // == latest
    EXPECT_FALSE(t.record(5));  // already in bits
    EXPECT_EQ(t.ack_bits(), 0b1U);
}

TEST(AckTracker, JumpOf32KeepsOldLatestInTopBit) {
    AckTracker t;
    t.record(0);
    t.record(32);
    EXPECT_EQ(t.ack(), 32);
    EXPECT_EQ(t.ack_bits(), 1U << 31U);
}

TEST(AckTracker, JumpPastWindowForgetsHistory) {
    AckTracker t;
    t.record(0);
    t.record(1);
    t.record(40);
    EXPECT_EQ(t.ack(), 40);
    EXPECT_EQ(t.ack_bits(), 0U);
    EXPECT_FALSE(t.record(1)) << "older than the window: untrackable";
}

TEST(AckTracker, WrapsAround) {
    AckTracker t;
    t.record(65534);
    t.record(65535);
    t.record(0);
    t.record(1);
    EXPECT_EQ(t.ack(), 1);
    EXPECT_EQ(t.ack_bits(), 0b111U);  // 0, 65535, 65534
}

TEST(AckTracker, OldPacketDoesNotMoveAck) {
    AckTracker t;
    t.record(50);
    EXPECT_TRUE(t.record(45));
    EXPECT_EQ(t.ack(), 50);
    EXPECT_EQ(t.ack_bits(), 1U << 4U);
}

}  // namespace
}  // namespace p2p::transport

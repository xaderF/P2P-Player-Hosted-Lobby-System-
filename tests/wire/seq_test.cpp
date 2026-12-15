#include "wire/seq.hpp"

#include <gtest/gtest.h>

namespace p2p::wire {
namespace {

// Compile-time checks: the helpers are constexpr, so the core cases are
// proven by the compiler as well as by the tests below.
static_assert(seq_greater_than(1, 0));
static_assert(seq_greater_than(0, 65535));
static_assert(!seq_greater_than(65535, 0));
static_assert(seq_diff(2, 65534) == 4);

TEST(Seq, OrdinaryComparison) {
    EXPECT_TRUE(seq_greater_than(10, 9));
    EXPECT_FALSE(seq_greater_than(9, 10));
    EXPECT_FALSE(seq_greater_than(5, 5));
    EXPECT_TRUE(seq_less_than(9, 10));
}

TEST(Seq, WrapsFrom65535ToZero) {
    EXPECT_TRUE(seq_greater_than(0, 65535));
    EXPECT_TRUE(seq_greater_than(5, 65530));
    EXPECT_FALSE(seq_greater_than(65535, 0));
    EXPECT_TRUE(seq_less_than(65535, 0));
}

TEST(Seq, HalfRangeBoundary) {
    // Exactly half the range ahead counts as newer; one more is "behind".
    EXPECT_TRUE(seq_greater_than(32768, 0));
    EXPECT_FALSE(seq_greater_than(32769, 0));
    EXPECT_TRUE(seq_greater_than(0, 32769));
    // The relation stays antisymmetric at the boundary.
    EXPECT_FALSE(seq_greater_than(0, 32768));
}

TEST(Seq, DiffIsSignedAndWraps) {
    EXPECT_EQ(seq_diff(10, 3), 7);
    EXPECT_EQ(seq_diff(3, 10), -7);
    EXPECT_EQ(seq_diff(0, 65535), 1);
    EXPECT_EQ(seq_diff(65535, 0), -1);
    EXPECT_EQ(seq_diff(100, 100), 0);
}

TEST(Seq, CountingThroughTheWrapStaysOrdered) {
    std::uint16_t prev = 65000;
    for (int i = 0; i < 2000; ++i) {
        const auto next = static_cast<std::uint16_t>(prev + 1);
        ASSERT_TRUE(seq_greater_than(next, prev)) << "at " << prev;
        ASSERT_EQ(seq_diff(next, prev), 1);
        prev = next;
    }
}

}  // namespace
}  // namespace p2p::wire

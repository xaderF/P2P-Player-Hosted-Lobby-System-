#include "transport/reliable_receiver.hpp"

#include <gtest/gtest.h>

#include "support/memory_network.hpp"

namespace p2p::transport {
namespace {

using Result = ReliableReceiver::Result;

class ReliableReceiverTest : public ::testing::Test {
protected:
    Result receive(std::uint16_t id) {
        // Payload = the id's low byte, so delivery order is checkable.
        return rx.receive(id, kFirstUserType, test::bytes({id & 0xFF}), out);
    }

    std::vector<int> delivered_ids() const {
        std::vector<int> ids;
        for (const auto& d : out) {
            ids.push_back(std::to_integer<int>(d.payload.at(0)));
        }
        return ids;
    }

    ReliableReceiver rx;
    std::vector<Delivery> out;
};

TEST_F(ReliableReceiverTest, InOrderDeliversImmediately) {
    EXPECT_EQ(receive(0), Result::Delivered);
    EXPECT_EQ(receive(1), Result::Delivered);
    EXPECT_EQ(delivered_ids(), (std::vector{0, 1}));
    EXPECT_EQ(rx.next_expected(), 2);
    EXPECT_EQ(out.front().channel, Channel::Reliable);
}

TEST_F(ReliableReceiverTest, EarlyMessagesWaitForTheGap) {
    EXPECT_EQ(receive(2), Result::Buffered);
    EXPECT_EQ(receive(1), Result::Buffered);
    EXPECT_TRUE(out.empty());
    EXPECT_EQ(rx.buffered(), 2U);

    EXPECT_EQ(receive(0), Result::Delivered);
    EXPECT_EQ(delivered_ids(), (std::vector{0, 1, 2}));
    EXPECT_EQ(rx.buffered(), 0U);
}

TEST_F(ReliableReceiverTest, DuplicatesAreDropped) {
    receive(0);
    EXPECT_EQ(receive(0), Result::Duplicate);  // already delivered
    receive(5);
    EXPECT_EQ(receive(5), Result::Duplicate);  // already buffered
    EXPECT_EQ(delivered_ids(), (std::vector{0}));
}

TEST_F(ReliableReceiverTest, FarAheadIsOutOfWindow) {
    EXPECT_EQ(receive(ReliableReceiver::kWindow), Result::OutOfWindow);
    EXPECT_EQ(receive(ReliableReceiver::kWindow - 1), Result::Buffered);
    EXPECT_EQ(rx.buffered(), 1U);
}

TEST_F(ReliableReceiverTest, WorksAcrossIdWraparound) {
    // Walk the receiver up to just below the wrap.
    for (int i = 0; i < 65534; ++i) {
        ASSERT_EQ(receive(static_cast<std::uint16_t>(i)), Result::Delivered);
    }
    out.clear();
    EXPECT_EQ(receive(0), Result::Buffered);       // after the wrap: early
    EXPECT_EQ(receive(65535), Result::Buffered);
    EXPECT_EQ(receive(65534), Result::Delivered);  // fills the gap, drains both
    ASSERT_EQ(out.size(), 3U);
    EXPECT_EQ(rx.next_expected(), 1);
    EXPECT_EQ(receive(65535), Result::Duplicate);
}

}  // namespace
}  // namespace p2p::transport

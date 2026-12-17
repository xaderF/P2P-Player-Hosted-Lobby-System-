#include "transport/net_sim.hpp"
#include "wire/header.hpp"

#include <gtest/gtest.h>

#include <array>
#include <vector>

#include "support/memory_network.hpp"

namespace p2p::transport {
namespace {

using namespace std::chrono_literals;
using platform::Address;
using platform::TimePoint;

class NetSimTest : public ::testing::Test {
  protected:
    /// Sends `count` one-byte packets (payload = index) from a sim to `dst`.
    void send_numbered(NetSim& sim, int count) {
        for (int i = 0; i < count; ++i) {
            sim.send(dst_addr, test::bytes({i & 0xFF}));
        }
    }

    /// Everything waiting at `dst`, as payload bytes.
    std::vector<int> received() {
        std::vector<int> out;
        std::array<std::byte, 64> buf{};
        while (auto got = dst.receive(buf)) {
            out.push_back(std::to_integer<int>(buf[0]));
        }
        return out;
    }

    test::MemoryNetwork net;
    Address src_addr = Address::loopback(1);
    Address dst_addr = Address::loopback(2);
    test::MemoryIo src{net, src_addr};
    test::MemoryIo dst{net, dst_addr};
    TimePoint now{};
};

TEST_F(NetSimTest, DefaultConfigPassesEverythingThroughOnUpdate) {
    NetSim sim{src, {}};
    sim.update(now);
    send_numbered(sim, 5);
    sim.update(now);
    EXPECT_EQ(received(), (std::vector{0, 1, 2, 3, 4}));
}

TEST_F(NetSimTest, LatencyHoldsPacketsBack) {
    NetSim sim{src, {.latency = 50ms}};
    sim.update(now);
    send_numbered(sim, 1);

    sim.update(now + 49ms);
    EXPECT_TRUE(received().empty());
    sim.update(now + 50ms);
    EXPECT_EQ(received().size(), 1U);
}

TEST_F(NetSimTest, DeadlineIsTheNextDelayedPacket) {
    NetSim sim{src, {.latency = 50ms}};
    sim.update(now);
    EXPECT_EQ(sim.next_deadline(), TimePoint::max());  // nothing queued
    send_numbered(sim, 1);
    EXPECT_EQ(sim.next_deadline(), now + 50ms);
    sim.update(now + 50ms);
    EXPECT_EQ(sim.next_deadline(), TimePoint::max());
}

TEST_F(NetSimTest, OversizeIncomingPacketIsNotTruncatedToAValidSize) {
    NetSim sim{dst, {.incoming = true}};
    std::vector<std::byte> big(wire::kMaxPacketSize + 1, std::byte{0x50});
    src.send(dst_addr, big);
    sim.update(now);
    std::array<std::byte, wire::kMaxPacketSize + 1> buf{};
    const auto got = sim.receive(buf);
    ASSERT_TRUE(got.has_value());
    EXPECT_EQ(got->size, wire::kMaxPacketSize + 1);  // Endpoint can now see it's oversize
}

TEST_F(NetSimTest, LossRateIsApproximatelyRight) {
    NetSim sim{src, {.loss = 0.30}};
    sim.update(now);
    send_numbered(sim, 10'000);
    sim.update(now);
    const auto got = received().size();
    EXPECT_GT(got, 6'700U);
    EXPECT_LT(got, 7'300U);
    EXPECT_EQ(sim.stats().dropped + got, 10'000U);
}

TEST_F(NetSimTest, FullLossDropsEverything) {
    NetSim sim{src, {.loss = 1.0}};
    send_numbered(sim, 100);
    sim.update(now);
    EXPECT_TRUE(received().empty());
}

TEST_F(NetSimTest, DuplicationSendsTwoCopies) {
    NetSim sim{src, {.duplicate = 1.0}};
    send_numbered(sim, 3);
    sim.update(now);
    EXPECT_EQ(received(), (std::vector{0, 0, 1, 1, 2, 2}));
}

TEST_F(NetSimTest, JitterReordersButLosesNothing) {
    // One packet per millisecond; delays vary by ±40 ms, so later packets
    // regularly overtake earlier ones.
    NetSim sim{src, {.latency = 50ms, .jitter = 40ms}};
    sim.update(now);
    for (int i = 0; i < 100; ++i) {
        sim.send(dst_addr, test::bytes({i}));
        now += 1ms;
        sim.update(now);
    }
    sim.update(now + 1s);
    const auto got = received();
    ASSERT_EQ(got.size(), 100U);
    EXPECT_FALSE(std::ranges::is_sorted(got)) << "jitter should reorder some packets";
}

TEST_F(NetSimTest, IncomingDirectionIsSimulatedToo) {
    NetSim sim{dst, {.latency = 30ms, .outgoing = false, .incoming = true}};
    src.send(dst_addr, test::bytes({9}));

    std::array<std::byte, 16> buf{};
    sim.update(now);
    EXPECT_FALSE(sim.receive(buf).has_value()) << "held back by incoming latency";
    sim.update(now + 30ms);
    const auto got = sim.receive(buf);
    ASSERT_TRUE(got.has_value());
    EXPECT_EQ(got->from, src_addr);
    EXPECT_EQ(buf[0], std::byte{9});
}

TEST_F(NetSimTest, SameSeedSameOutcome) {
    auto run = [&](std::uint32_t seed) {
        test::MemoryNetwork n;
        test::MemoryIo s{n, src_addr};
        test::MemoryIo d{n, dst_addr};
        NetSim sim{s, {.loss = 0.5, .seed = seed}};
        for (int i = 0; i < 200; ++i) {
            sim.send(dst_addr, test::bytes({i}));
        }
        sim.update(now);
        std::vector<int> out;
        std::array<std::byte, 8> buf{};
        while (d.receive(buf)) {
            out.push_back(std::to_integer<int>(buf[0]));
        }
        return out;
    };
    EXPECT_EQ(run(7), run(7));
    EXPECT_NE(run(7), run(8));
}

}  // namespace
}  // namespace p2p::transport

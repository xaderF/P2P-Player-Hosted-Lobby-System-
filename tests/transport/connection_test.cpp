// Connection in isolation: two connections wired back to back, with the
// test deciding which packets get delivered, dropped, or reordered.

#include "transport/connection.hpp"

#include <gtest/gtest.h>

#include <random>
#include <utility>
#include <vector>

#include "support/memory_network.hpp"
#include "wire/buffer.hpp"

namespace p2p::transport {
namespace {

using namespace std::chrono_literals;
using platform::Address;
using platform::TimePoint;

constexpr std::uint8_t kChat = kFirstUserType;

struct Packet {
    wire::PacketHeader header;
    std::vector<std::byte> body;
};

Packet decode(std::span<const std::byte> raw) {
    wire::BufferReader r{raw};
    const auto header = wire::read_header(r);
    EXPECT_TRUE(header.has_value());
    const auto body = r.read_remaining();
    return Packet{*header, {body.begin(), body.end()}};
}

class ConnectionTest : public ::testing::Test {
  protected:
    ConnectionTest() { reset(ConnectionState::Connecting); }

    void reset(ConnectionState a_initial, ConnectionConfig config = {}) {
        a_out.clear();
        b_out.clear();
        a = std::make_unique<Connection>(
            Address::loopback(2), a_initial, config,
            [this](std::span<const std::byte> p) { a_out.push_back(decode(p)); }, now);
        b = std::make_unique<Connection>(
            Address::loopback(1), ConnectionState::Connected, config,
            [this](std::span<const std::byte> p) { b_out.push_back(decode(p)); }, now);
    }

    /// Delivers (and clears) everything `from` has sent to `to`.
    std::vector<Delivery> flush(std::vector<Packet>& from, Connection& to) {
        std::vector<Delivery> delivered;
        for (const auto& p : from) {
            to.on_packet(p.header, p.body, now, delivered);
        }
        from.clear();
        return delivered;
    }

    /// Completes the handshake: A says Hello, B answers.
    void connect() {
        a->update(now);
        flush(a_out, *b);
        b->update(now);
        flush(b_out, *a);
        ASSERT_EQ(a->state(), ConnectionState::Connected);
    }

    static std::size_t count_type(const std::vector<Packet>& packets, std::uint8_t type) {
        return static_cast<std::size_t>(std::ranges::count_if(
            packets, [type](const Packet& p) { return p.header.type == type; }));
    }

    /// Messages of `type` sent, alone or inside bundles.
    static std::size_t count_messages(const std::vector<Packet>& packets, std::uint8_t type) {
        std::size_t n = 0;
        for (const auto& p : packets) {
            if (p.header.type == type) {
                ++n;
            } else if (p.header.type == std::to_underlying(ControlType::Bundle)) {
                wire::BufferReader r{p.body};
                while (r.remaining() > 0) {
                    const auto t = r.read_u8();
                    r.read_u16();
                    r.read_bytes(r.read_u16());
                    n += r.ok() && t == type ? 1U : 0U;
                }
            }
        }
        return n;
    }

    TimePoint now{};
    std::vector<Packet> a_out;
    std::vector<Packet> b_out;
    std::unique_ptr<Connection> a;
    std::unique_ptr<Connection> b;
};

constexpr auto kHello = std::to_underlying(ControlType::Hello);
constexpr auto kKeepAlive = std::to_underlying(ControlType::KeepAlive);
constexpr auto kDisconnect = std::to_underlying(ControlType::Disconnect);

// --- handshake ---------------------------------------------------------------

TEST_F(ConnectionTest, StalePacketsFromAnOldConnectionDontCompleteTheHandshake) {
    // A is connecting with salt 7; something with another salt (e.g. a
    // keep-alive from the peer's old connection) must not count as a reply.
    a = std::make_unique<Connection>(
        Address::loopback(2), ConnectionState::Connecting, ConnectionConfig{},
        [this](std::span<const std::byte> p) { a_out.push_back(decode(p)); }, now, 7);
    std::vector<Delivery> out;
    a->on_packet(wire::PacketHeader{.type = std::to_underlying(ControlType::KeepAlive),
                                    .flags = wire::flag::kHasAck,
                                    .salt = 99},
                 {}, now, out);
    EXPECT_EQ(a->state(), ConnectionState::Connecting);
    EXPECT_EQ(a->stats().wrong_salt, 1U);

    a->on_packet(wire::PacketHeader{.type = std::to_underlying(ControlType::Ack), .salt = 7}, {},
                 now, out);
    EXPECT_EQ(a->state(), ConnectionState::Connected);
}

TEST_F(ConnectionTest, EveryPacketCarriesTheSalt) {
    a = std::make_unique<Connection>(
        Address::loopback(2), ConnectionState::Connecting, ConnectionConfig{},
        [this](std::span<const std::byte> p) { a_out.push_back(decode(p)); }, now, 0xC0FFEE);
    a->update(now);
    ASSERT_FALSE(a_out.empty());
    for (const auto& p : a_out) {
        EXPECT_EQ(p.header.salt, 0xC0FFEEU);
    }
}

// --- next_deadline (lets the main loop sleep instead of polling) ----------------

TEST_F(ConnectionTest, DeadlineWhileConnectingIsTheNextHello) {
    EXPECT_EQ(a->next_deadline(), TimePoint::min());  // nothing sent yet: Hello is due now
    a->update(now);
    EXPECT_EQ(a->next_deadline(), now + ConnectionConfig{}.hello_interval);
}

/// Phase 8 soak: run past the 16-bit wrap of both packet seq and reliable
/// message id, at 10% loss each way with 10 ms of latency, and check that
/// nothing is lost, duplicated, reordered or left pending, the RTT
/// estimate stays sane, and the connection never times out. At game rates
/// a real session wraps seq in 30-60 minutes; here it takes seconds.
TEST(ConnectionSoak, SurvivesSequenceAndMessageIdWraparound) {
    TimePoint now{};
    std::mt19937 rng{2026};
    std::bernoulli_distribution lost{0.10};
    // Packets in flight, delivered one step (10 ms) after they were sent.
    std::vector<Packet> a_wire;
    std::vector<Packet> b_wire;
    Connection a{Address::loopback(2),
                 ConnectionState::Connecting,
                 {},
                 [&](std::span<const std::byte> p) { a_wire.push_back(decode(p)); },
                 now,
                 77};
    Connection b{Address::loopback(1),
                 ConnectionState::Connected,
                 {},
                 [&](std::span<const std::byte> p) { b_wire.push_back(decode(p)); },
                 now,
                 77};

    constexpr std::uint32_t kMessages = 70'000;  // > 65,536 message ids
    std::uint32_t queued = 0;
    std::uint32_t next_expected = 0;
    std::uint64_t unreliable = 0;
    const auto deliver = [&](std::vector<Packet>& wire, Connection& to) {
        std::vector<Delivery> out;
        for (const auto& p : std::exchange(wire, {})) {
            if (!lost(rng)) {
                to.on_packet(p.header, p.body, now, out);
            }
        }
        return out;
    };

    for (int step = 0; step < 200'000 && next_expected < kMessages; ++step) {
        // One reliable message and one unreliable each way a step: about
        // the pattern of a busy room (chat/lobby events, inputs and
        // snapshots), and enough packets to wrap both peers' seq.
        for (int k = 0; k < 1 && queued < kMessages; ++k) {
            std::array<std::byte, 4> payload{};
            wire::BufferWriter w{payload};
            w.write_u32(queued);
            if (a.queue_reliable(kChat, w.written())) {
                ++queued;
            }
        }
        if (a.state() == ConnectionState::Connected) {
            a.send_unreliable(kChat + 1, test::bytes_of("u"), now);
            b.send_unreliable(kChat + 1, test::bytes_of("s"), now);
        }
        a.update(now);
        b.update(now);
        now += 10ms;
        for (const auto& d : deliver(a_wire, b)) {
            if (d.channel == Channel::Unreliable) {
                ++unreliable;
                continue;
            }
            wire::BufferReader r{d.payload};
            ASSERT_EQ(r.read_u32(), next_expected) << "lost, duplicated or out of order";
            ++next_expected;
        }
        deliver(b_wire, a);
        ASSERT_NE(a.state(), ConnectionState::Closed) << "timed out at step " << step;
        ASSERT_NE(b.state(), ConnectionState::Closed) << "timed out at step " << step;
        ASSERT_LE(a.reliable_pending(), ConnectionConfig{}.max_reliable_queue);
    }

    EXPECT_EQ(next_expected, kMessages) << "every message delivered";
    EXPECT_GT(a.stats().packets_sent, 65'536U) << "seq wrapped";
    EXPECT_GT(b.stats().packets_sent, 65'536U) << "and the peer's seq too";
    EXPECT_GT(unreliable, 0U);
    // Drain: everything ends up acked.
    for (int i = 0; i < 200 && a.reliable_pending() > 0; ++i) {
        a.update(now);
        b.update(now);
        now += 10ms;
        deliver(a_wire, b);
        deliver(b_wire, a);
    }
    EXPECT_EQ(a.reliable_pending(), 0U);
    // One step of latency each way, sampled at step boundaries: ~20 ms.
    EXPECT_LT(a.rtt(), platform::Duration{60ms});
    EXPECT_GT(a.stats().reliable_resent, 0U) << "the loss really happened";
}

/// a → b drops every 4th packet. `b_talks`: b sends as often as a (acks
/// ride on its packets); otherwise b only sends heartbeats, so most of a's
/// packets are never reported on.
ConnectionStats lossy_one_way(bool b_talks) {
    TimePoint now{};
    std::vector<Packet> a_wire;
    std::vector<Packet> b_wire;
    Connection a{Address::loopback(2),
                 ConnectionState::Connecting,
                 {},
                 [&](std::span<const std::byte> p) { a_wire.push_back(decode(p)); },
                 now,
                 9};
    Connection b{Address::loopback(1),
                 ConnectionState::Connected,
                 {},
                 [&](std::span<const std::byte> p) { b_wire.push_back(decode(p)); },
                 now,
                 9};
    std::vector<Delivery> out;
    int n = 0;
    for (int step = 0; step < 2000; ++step) {
        if (a.state() == ConnectionState::Connected) {
            a.send_unreliable(kChat, test::bytes_of("x"), now);
            if (b_talks) {
                b.send_unreliable(kChat, test::bytes_of("y"), now);
            }
        }
        a.update(now);
        b.update(now);
        now += 10ms;
        for (const auto& p : std::exchange(a_wire, {})) {
            if (++n % 4 != 0) {
                b.on_packet(p.header, p.body, now, out);
            }
        }
        for (const auto& p : std::exchange(b_wire, {})) {
            a.on_packet(p.header, p.body, now, out);
        }
    }
    return a.stats();
}

double loss_rate(const ConnectionStats& s) {
    return static_cast<double>(s.packets_lost) /
           static_cast<double>(s.packets_acked + s.packets_lost);
}

TEST(ConnectionLoss, LostPacketsAreCountedOnceTheyLeaveTheAckWindow) {
    const auto s = lossy_one_way(true);
    ASSERT_GT(s.packets_acked + s.packets_lost, 1900U);
    EXPECT_NEAR(loss_rate(s), 0.25, 0.01);
}

TEST(ConnectionLoss, SparseAcksDoNotLookLikeLoss) {
    // b acks only in its 1 s heartbeats: each covers a's last 33 packets,
    // and the ~70 before them were never reported on. Those aren't lost.
    const auto s = lossy_one_way(false);
    EXPECT_LT(s.packets_acked + s.packets_lost, 1000U) << "most were never reported on";
    EXPECT_GT(s.packets_acked + s.packets_lost, 100U);
    EXPECT_NEAR(loss_rate(s), 0.25, 0.05);
}

TEST(ConnectionMemory, StaysSmall) {
    // The sent-packet history dominates; see kSentHistory. A host holds up
    // to 8 of these, a busy relay-free matchmaker none.
    EXPECT_LT(sizeof(Connection), 20U * 1024U);
}

TEST_F(ConnectionTest, IdleConnectedDeadlineIsTheHeartbeat) {
    connect();
    a->update(now);  // settle any pending ack
    flush(a_out, *b);
    const auto deadline = a->next_deadline();
    EXPECT_GT(deadline, now);
    EXPECT_LE(deadline, now + ConnectionConfig{}.heartbeat_interval);
}

TEST_F(ConnectionTest, QueuedReliableIsDueImmediatelyThenAtTheResend) {
    connect();
    a->update(now);
    ASSERT_TRUE(a->queue_reliable(kChat, test::bytes_of("x")));
    EXPECT_EQ(a->next_deadline(), TimePoint::min());
    a->update(now);  // sends it
    const auto deadline = a->next_deadline();
    EXPECT_GT(deadline, now);
    EXPECT_LE(deadline, now + 3 * ConnectionConfig{}.min_resend_interval);
}

TEST_F(ConnectionTest, PendingAckIsDueImmediately) {
    connect();
    b->update(now);
    flush(b_out, *a);
    a->update(now);
    flush(a_out, *b);
    ASSERT_TRUE(b->queue_reliable(kChat, test::bytes_of("ping")));
    b->update(now);
    flush(b_out, *a);  // A received something reliable: it owes an ack
    EXPECT_EQ(a->next_deadline(), TimePoint::min());
}

TEST_F(ConnectionTest, ClosedConnectionHasNoDeadline) {
    a->close(now);
    EXPECT_EQ(a->next_deadline(), TimePoint::max());
}

TEST_F(ConnectionTest, HelloRepeatsUntilAnswered) {
    a->update(now);
    EXPECT_EQ(count_type(a_out, kHello), 1U);
    now += 50ms;
    a->update(now);
    EXPECT_EQ(count_type(a_out, kHello), 1U) << "not yet time to repeat";
    now += 50ms;
    a->update(now);
    EXPECT_EQ(count_type(a_out, kHello), 2U);
}

TEST_F(ConnectionTest, AnyReplyCompletesHandshake) {
    connect();
    EXPECT_EQ(b->state(), ConnectionState::Connected);
}

TEST_F(ConnectionTest, ConnectTimesOutWhenNobodyAnswers) {
    for (int i = 0; i < 49; ++i) {
        now += 100ms;
        a->update(now);
    }
    EXPECT_EQ(a->state(), ConnectionState::Connecting);
    now += 100ms;
    a->update(now);
    EXPECT_EQ(a->state(), ConnectionState::Closed);
    EXPECT_EQ(a->close_reason(), CloseReason::ConnectTimeout);
}

TEST_F(ConnectionTest, UnreliableIsRefusedWhileConnecting) {
    EXPECT_FALSE(a->send_unreliable(kChat, test::bytes({1}), now));
}

TEST_F(ConnectionTest, ReliableQueuedWhileConnectingIsSentAfterwards) {
    ASSERT_TRUE(a->queue_reliable(kChat, test::bytes_of("early")));
    a->update(now);
    EXPECT_EQ(count_type(a_out, kChat), 0U) << "only Hello while connecting";

    flush(a_out, *b);
    b->update(now);
    flush(b_out, *a);  // A is now connected
    a->update(now);
    const auto got = flush(a_out, *b);
    ASSERT_EQ(got.size(), 1U);
    EXPECT_EQ(test::string_of(got[0].payload), "early");
}

// --- message validation --------------------------------------------------------

TEST_F(ConnectionTest, RejectsReservedTypesAndOversizePayloads) {
    connect();
    EXPECT_FALSE(a->queue_reliable(kHello, {}));
    EXPECT_FALSE(a->send_unreliable(kFirstUserType - 1, {}, now));

    const std::vector<std::byte> max(kMaxPayloadSize);
    const std::vector<std::byte> too_big(kMaxPayloadSize + 1);
    EXPECT_TRUE(a->queue_reliable(kChat, max));
    EXPECT_TRUE(a->send_unreliable(kChat, max, now));
    EXPECT_FALSE(a->queue_reliable(kChat, too_big));
    EXPECT_FALSE(a->send_unreliable(kChat, too_big, now));
}

TEST_F(ConnectionTest, ReliableQueueHasACap) {
    ConnectionConfig config;
    config.max_reliable_queue = 3;
    reset(ConnectionState::Connecting, config);
    for (int i = 0; i < 3; ++i) {
        EXPECT_TRUE(a->queue_reliable(kChat, {}));
    }
    EXPECT_FALSE(a->queue_reliable(kChat, {}));
}

// --- reliable channel -----------------------------------------------------------

TEST_F(ConnectionTest, ReliableMessageIsAckedAndRemoved) {
    connect();
    a->queue_reliable(kChat, test::bytes_of("hi"));
    a->update(now);
    EXPECT_EQ(a->reliable_pending(), 1U);

    const auto got = flush(a_out, *b);
    ASSERT_EQ(got.size(), 1U);
    b->update(now);  // B acks
    flush(b_out, *a);
    EXPECT_EQ(a->reliable_pending(), 0U);
    EXPECT_EQ(a->stats().reliable_acked, 1U);
}

TEST_F(ConnectionTest, LostReliableMessageIsResent) {
    connect();
    a->queue_reliable(kChat, test::bytes_of("retry me"));
    a->update(now);
    ASSERT_EQ(count_type(a_out, kChat), 1U);
    a_out.clear();  // the network eats it

    now += 50ms;
    a->update(now);
    EXPECT_EQ(count_type(a_out, kChat), 0U) << "too early to resend";

    now += 200ms;
    a->update(now);
    ASSERT_EQ(count_type(a_out, kChat), 1U);
    EXPECT_EQ(a->stats().reliable_resent, 1U);

    const auto got = flush(a_out, *b);
    ASSERT_EQ(got.size(), 1U);
    EXPECT_EQ(test::string_of(got[0].payload), "retry me");
}

TEST_F(ConnectionTest, ResendsBackOffExponentiallyUpToTheCeiling) {
    connect();  // RTT ~0 here, so the timeout starts at the 100 ms floor
    a->queue_reliable(kChat, test::bytes_of("into the void"));
    a->update(now);
    ASSERT_EQ(count_type(a_out, kChat), 1U);

    // Nothing ever gets through. Step in 10 ms ticks and note each resend.
    std::vector<std::chrono::milliseconds> gaps;
    auto last = now;
    for (int i = 0; i < 400; ++i) {  // 4 s: under the 5 s timeout
        a_out.clear();
        now += 10ms;
        a->update(now);
        if (count_type(a_out, kChat) > 0) {
            gaps.push_back(std::chrono::duration_cast<std::chrono::milliseconds>(now - last));
            last = now;
        }
    }
    ASSERT_GE(gaps.size(), 4U);
    EXPECT_EQ(gaps[0], 100ms);
    EXPECT_EQ(gaps[1], 200ms);
    for (std::size_t i = 2; i < gaps.size(); ++i) {
        EXPECT_EQ(gaps[i], 300ms) << "capped at max_resend_interval";
    }
    // A fixed 100 ms would have sent ~40 copies in 4 s.
    EXPECT_LE(a->stats().reliable_resent, 14U);
}

TEST_F(ConnectionTest, SlowLinkNeverResendsBeforeAnAckCouldArrive) {
    connect();
    // Teach A a 400 ms round trip, 200 ms each way on the wire: longer than
    // the 300 ms backoff ceiling. (B answers at once, so its ack_delay is 0.)
    for (int i = 0; i < 40; ++i) {
        a->queue_reliable(kChat, test::bytes_of("x"));
        a->update(now);
        now += 200ms;
        flush(a_out, *b);
        b->update(now);
        now += 200ms;
        flush(b_out, *a);
    }
    ASSERT_NEAR(static_cast<double>(a->rtt().count()), 400'000.0, 20'000.0);
    const auto resent_before = a->stats().reliable_resent;

    a->queue_reliable(kChat, test::bytes_of("slow"));
    a->update(now);
    a_out.clear();
    now += 390ms;
    a->update(now);
    EXPECT_EQ(count_type(a_out, kChat), 0U) << "the ack can't be back yet";
    EXPECT_EQ(a->stats().reliable_resent, resent_before);
}

TEST_F(ConnectionTest, AStallDoesNotStretchResendsPastASecond) {
    // One message's ack comes back after a 6 s stall (a sleeping laptop),
    // which inflates the RTT estimate. A message lost afterwards must
    // still be resent within a second, not after mean + 4 × deviation.
    connect();
    a->queue_reliable(kChat, test::bytes_of("before"));
    a->update(now);
    now += 4s;  // under the 5 s timeout: nothing closes
    b->update(now);
    flush(a_out, *b);
    now += 2s;
    b->update(now);
    flush(b_out, *a);
    a->update(now);
    ASSERT_GT(a->rtt() + (4 * a->rtt_deviation()), platform::Duration{3s})
        << "the estimate is inflated";

    a_out.clear();
    a->queue_reliable(kChat, test::bytes_of("after"));
    a->update(now);
    ASSERT_EQ(count_type(a_out, kChat), 1U);
    a_out.clear();  // lost
    now += 1s;
    a->update(now);
    EXPECT_EQ(count_type(a_out, kChat), 1U) << "resent after at most a second";
}

TEST_F(ConnectionTest, NextDeadlineFollowsTheBackoff) {
    connect();
    a->update(now);
    flush(a_out, *b);
    a->queue_reliable(kChat, test::bytes_of("x"));
    a->update(now);
    a_out.clear();
    now += 100ms;
    a->update(now);  // first resend
    ASSERT_EQ(count_type(a_out, kChat), 1U);
    a_out.clear();
    EXPECT_EQ(a->next_deadline(), now + 200ms);
}

TEST_F(ConnectionTest, AnAckHeldByThePeerDoesNotInflateTheRtt) {
    // 40 ms each way. B's prompt ack is lost, so A's packet is acked only
    // by B's heartbeat a second later. Without ack_delay, A would measure
    // ~1 s; with it, A subtracts the second B says it held the ack.
    connect();
    for (int i = 0; i < 20; ++i) {  // settle the estimate at 80 ms
        a->queue_reliable(kChat, test::bytes_of("x"));
        a->update(now);
        now += 40ms;
        flush(a_out, *b);
        b->update(now);
        now += 40ms;
        flush(b_out, *a);
    }
    const auto before = a->rtt();
    ASSERT_NEAR(static_cast<double>(before.count()), 80'000.0, 10'000.0);

    a->queue_reliable(kChat, test::bytes_of("ack me late"));
    a->update(now);
    now += 40ms;
    flush(a_out, *b);
    b->update(now);
    b_out.clear();  // the prompt ack is lost
    a_out.clear();  // and so are A's resends meanwhile
    now += 1s;
    b->update(now);  // heartbeat: carries the ack, held for ~1 s
    ASSERT_FALSE(b_out.empty());
    EXPECT_GE(b_out.back().header.ack_delay, 9'000) << "~1 s in 100 µs units";
    now += 40ms;
    flush(b_out, *a);

    EXPECT_NEAR(static_cast<double>(a->rtt().count()), static_cast<double>(before.count()),
                10'000.0)
        << "the held second must not count as network time";
}

TEST_F(ConnectionTest, LostAckCausesResendButNoDuplicateDelivery) {
    connect();
    a->queue_reliable(kChat, test::bytes_of("once"));
    a->update(now);
    EXPECT_EQ(flush(a_out, *b).size(), 1U);
    b->update(now);
    b_out.clear();  // the ack is lost

    now += 500ms;
    a->update(now);  // resend
    EXPECT_TRUE(flush(a_out, *b).empty()) << "receiver must drop the duplicate";
    EXPECT_EQ(b->stats().duplicates_dropped, 1U);

    b->update(now);
    flush(b_out, *a);
    EXPECT_EQ(a->reliable_pending(), 0U);
}

TEST_F(ConnectionTest, ReorderedReliableMessagesArriveInOrder) {
    connect();
    for (const auto* text : {"one", "two", "three"}) {
        a->queue_reliable(kChat, test::bytes_of(text));
    }
    a->update(now);
    std::ranges::reverse(a_out);
    const auto got = flush(a_out, *b);
    ASSERT_EQ(got.size(), 3U);
    EXPECT_EQ(test::string_of(got[0].payload), "one");
    EXPECT_EQ(test::string_of(got[1].payload), "two");
    EXPECT_EQ(test::string_of(got[2].payload), "three");
}

TEST_F(ConnectionTest, InFlightReliableMessagesAreCapped) {
    connect();
    for (int i = 0; i < 100; ++i) {
        a->queue_reliable(kChat, {});
    }
    a->update(now);
    EXPECT_EQ(count_messages(a_out, kChat), ConnectionConfig{}.max_reliable_in_flight);

    // Acking the first batch opens the window for the next.
    flush(a_out, *b);
    b->update(now);
    flush(b_out, *a);
    EXPECT_EQ(a->reliable_pending(), 68U);
    a->update(now);
    EXPECT_EQ(count_messages(a_out, kChat), 32U);
}

TEST_F(ConnectionTest, MessagesDueTogetherShareAPacket) {
    connect();
    a->update(now);
    flush(a_out, *b);
    for (const auto* text : {"one", "two", "three"}) {
        a->queue_reliable(kChat, test::bytes_of(text));
    }
    a->update(now);
    ASSERT_EQ(a_out.size(), 1U) << "one packet for all three";
    EXPECT_EQ(a_out[0].header.type, std::to_underlying(ControlType::Bundle));
    EXPECT_TRUE(a_out[0].header.has(wire::flag::kReliable));
    EXPECT_EQ(a->stats().bundles_sent, 1U);
    EXPECT_EQ(a->stats().messages_bundled, 3U);

    const auto got = flush(a_out, *b);
    ASSERT_EQ(got.size(), 3U);
    EXPECT_EQ(test::string_of(got[0].payload), "one");
    EXPECT_EQ(test::string_of(got[1].payload), "two");
    EXPECT_EQ(test::string_of(got[2].payload), "three");

    // One ack covers the whole bundle.
    b->update(now);
    flush(b_out, *a);
    EXPECT_EQ(a->reliable_pending(), 0U);
}

TEST_F(ConnectionTest, ALoneMessageKeepsThePlainFormat) {
    connect();
    a->update(now);
    flush(a_out, *b);
    a->queue_reliable(kChat, test::bytes_of("solo"));
    a->update(now);
    ASSERT_EQ(count_type(a_out, kChat), 1U);
    EXPECT_EQ(a->stats().bundles_sent, 0U);
}

TEST_F(ConnectionTest, BundlesSplitToFitThePacketSize) {
    connect();
    a->update(now);
    flush(a_out, *b);
    // Three maximum-size messages: no two fit in one packet.
    const std::vector<std::byte> big(kMaxPayloadSize, std::byte{'x'});
    for (int i = 0; i < 3; ++i) {
        ASSERT_TRUE(a->queue_reliable(kChat, big));
    }
    // And 40 small ones: at most kMaxBundleMessages per bundle.
    for (int i = 0; i < 29; ++i) {
        a->queue_reliable(kChat, test::bytes_of("s"));
    }
    a->update(now);
    for (const auto& p : a_out) {
        EXPECT_LE(wire::kHeaderSize + p.body.size(), kMaxConnectionPacketSize);
    }
    EXPECT_EQ(count_messages(a_out, kChat), 32U);
    const auto got = flush(a_out, *b);
    ASSERT_EQ(got.size(), 32U);
    EXPECT_EQ(got[0].payload.size(), kMaxPayloadSize);
    EXPECT_EQ(got[2].payload.size(), kMaxPayloadSize);
    EXPECT_EQ(test::string_of(got[3].payload), "s");
}

TEST_F(ConnectionTest, ResentMessagesAreBundledToo) {
    connect();
    a->update(now);
    flush(a_out, *b);
    for (const auto* text : {"one", "two"}) {
        a->queue_reliable(kChat, test::bytes_of(text));
    }
    a->update(now);
    a_out.clear();  // the bundle is lost
    now += 200ms;
    a->update(now);
    ASSERT_EQ(a_out.size(), 1U) << "both resent in one packet";
    EXPECT_EQ(a->stats().reliable_resent, 2U);
    EXPECT_EQ(flush(a_out, *b).size(), 2U);
}

TEST_F(ConnectionTest, MalformedBundleDeliversOnlyTheGoodEntries) {
    connect();
    std::array<std::byte, 64> buf{};
    wire::BufferWriter w{buf};
    w.write_u8(kChat);  // a good entry
    w.write_u16(0);
    w.write_u16(2);
    w.write_bytes(test::bytes_of("ok"));
    w.write_u8(kChat);  // claims 50 bytes, has 1
    w.write_u16(1);
    w.write_u16(50);
    w.write_u8(0);
    wire::PacketHeader h{.type = std::to_underlying(ControlType::Bundle),
                         .flags = wire::flag::kReliable,
                         .seq = 100};
    std::vector<Delivery> out;
    b->on_packet(h, w.written(), now, out);
    ASSERT_EQ(out.size(), 1U);
    EXPECT_EQ(test::string_of(out[0].payload), "ok");

    // A control type inside a bundle is refused too.
    std::array<std::byte, 8> bad{};
    wire::BufferWriter bw{bad};
    bw.write_u8(std::to_underlying(ControlType::Disconnect));
    bw.write_u16(1);
    bw.write_u16(0);
    h.seq = 101;
    out.clear();
    b->on_packet(h, bw.written(), now, out);
    EXPECT_TRUE(out.empty());
    EXPECT_EQ(b->state(), ConnectionState::Connected);
}

// --- unreliable channel ---------------------------------------------------------

TEST_F(ConnectionTest, StaleUnreliablePacketsAreDropped) {
    connect();
    a->send_unreliable(kChat, test::bytes({1}), now);
    a->send_unreliable(kChat, test::bytes({2}), now);
    std::ranges::reverse(a_out);  // newer one arrives first

    const auto got = flush(a_out, *b);
    ASSERT_EQ(got.size(), 1U);
    EXPECT_EQ(got[0].payload, test::bytes({2}));
    EXPECT_EQ(got[0].channel, Channel::Unreliable);
    EXPECT_EQ(b->stats().stale_dropped, 1U);
}

TEST_F(ConnectionTest, UnreliableTypesAreSequencedIndependently) {
    // A newer SNAPSHOT must not make an older INPUT look stale, and vice versa.
    constexpr std::uint8_t kInput = kFirstUserType + 1;
    constexpr std::uint8_t kSnapshot = kFirstUserType + 2;
    connect();
    a->send_unreliable(kInput, test::bytes({1}), now);
    a->send_unreliable(kSnapshot, test::bytes({2}), now);
    std::ranges::reverse(a_out);  // the snapshot overtakes the input

    const auto got = flush(a_out, *b);
    ASSERT_EQ(got.size(), 2U);
    EXPECT_EQ(b->stats().stale_dropped, 0U);

    // Within one type, older still loses to newer.
    a->send_unreliable(kInput, test::bytes({3}), now);
    a->send_unreliable(kInput, test::bytes({4}), now);
    std::ranges::reverse(a_out);
    EXPECT_EQ(flush(a_out, *b).size(), 1U);
    EXPECT_EQ(b->stats().stale_dropped, 1U);
}

TEST_F(ConnectionTest, DuplicatedUnreliablePacketIsDeliveredOnce) {
    connect();
    a->send_unreliable(kChat, test::bytes({7}), now);
    a_out.push_back(a_out.back());
    EXPECT_EQ(flush(a_out, *b).size(), 1U);
}

// --- liveness -------------------------------------------------------------------

TEST_F(ConnectionTest, AcksAreNeverAckedBack) {
    connect();
    a->update(now);
    flush(a_out, *b);
    b->update(now);
    flush(b_out, *a);

    // Both sides are idle: nothing should bounce back and forth.
    for (int i = 0; i < 10; ++i) {
        now += 10ms;
        a->update(now);
        b->update(now);
        flush(a_out, *b);
        flush(b_out, *a);
    }
    EXPECT_LE(a->stats().packets_sent + b->stats().packets_sent, 6U);
}

TEST_F(ConnectionTest, HeartbeatIsAnsweredWithAck) {
    connect();
    now += 500ms;
    b->send_unreliable(kChat, {}, now);  // B was recently active: no heartbeat due
    b_out.clear();

    now += 500ms;
    a->update(now);
    ASSERT_EQ(count_type(a_out, kKeepAlive), 1U);
    const auto heartbeat_seq = a_out.back().header.seq;
    flush(a_out, *b);
    b->update(now);

    ASSERT_EQ(b_out.size(), 1U);
    EXPECT_EQ(b_out[0].header.type, std::to_underlying(ControlType::Ack));
    EXPECT_TRUE(b_out[0].header.has(wire::flag::kHasAck));
    EXPECT_EQ(b_out[0].header.ack, heartbeat_seq);
}

TEST_F(ConnectionTest, IdleConnectionSendsHeartbeat) {
    connect();
    a->update(now);
    a_out.clear();

    now += 900ms;
    a->update(now);
    EXPECT_TRUE(a_out.empty());
    now += 100ms;
    a->update(now);
    EXPECT_EQ(count_type(a_out, kKeepAlive), 1U);
}

TEST_F(ConnectionTest, SilentPeerTimesOut) {
    connect();
    now += 4999ms;
    a->update(now);
    EXPECT_EQ(a->state(), ConnectionState::Connected);
    now += 1ms;
    a->update(now);
    EXPECT_EQ(a->state(), ConnectionState::Closed);
    EXPECT_EQ(a->close_reason(), CloseReason::Timeout);
}

TEST_F(ConnectionTest, CloseNotifiesPeer) {
    connect();
    a->close(now);
    EXPECT_EQ(a->close_reason(), CloseReason::LocalClosed);
    EXPECT_GE(count_type(a_out, kDisconnect), 1U);

    flush(a_out, *b);
    EXPECT_EQ(b->state(), ConnectionState::Closed);
    EXPECT_EQ(b->close_reason(), CloseReason::RemoteClosed);
}

TEST_F(ConnectionTest, MeasuresRoundTripTime) {
    connect();  // the instant handshake contributes a 0 ms sample; it decays away
    for (int i = 0; i < 60; ++i) {
        // Reliable messages ask for an immediate ack, so each round trip
        // produces one clean sample.
        a->queue_reliable(kChat, {});
        a->update(now);
        now += 30ms;  // one way
        flush(a_out, *b);
        b->update(now);
        now += 30ms;  // and back
        flush(b_out, *a);
    }
    EXPECT_NEAR(static_cast<double>(a->rtt().count()), 60'000.0, 2'000.0);
}

}  // namespace
}  // namespace p2p::transport

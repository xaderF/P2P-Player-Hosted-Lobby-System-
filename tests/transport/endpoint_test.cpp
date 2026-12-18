// Endpoint over an in-memory network, optionally through NetSim. Time is a
// FakeClock, so multi-second scenarios run in milliseconds and are fully
// deterministic.

#include "transport/endpoint.hpp"

#include <gtest/gtest.h>

#include <memory>
#include <optional>
#include <vector>

#include "platform/clock.hpp"
#include "support/memory_network.hpp"
#include "transport/net_sim.hpp"
#include "wire/buffer.hpp"

namespace p2p::transport {
namespace {

using namespace std::chrono_literals;
using platform::Address;

constexpr std::uint8_t kChat = kFirstUserType;
constexpr std::uint8_t kMove = kFirstUserType + 1;

/// One simulated machine: address → MemoryIo → (NetSim) → Endpoint.
struct Peer {
    Peer(test::MemoryNetwork& net, Address address, EndpointConfig config,
         std::optional<NetSimConfig> sim = std::nullopt)
        : addr{address}, io{net, address} {
        if (sim) {
            netsim = std::make_unique<NetSim>(io, *sim);
        }
        endpoint =
            std::make_unique<Endpoint>(netsim ? static_cast<PacketIo&>(*netsim) : io, config);
    }

    void step(platform::TimePoint now) {
        endpoint->receive_all(now);
        endpoint->update(now);
        for (auto& e : endpoint->drain_events()) {
            events.push_back(std::move(e));
        }
    }

    template <typename T>
    std::vector<T> events_of() const {
        std::vector<T> out;
        for (const auto& e : events) {
            if (const auto* x = std::get_if<T>(&e)) {
                out.push_back(*x);
            }
        }
        return out;
    }

    Address addr;
    test::MemoryIo io;
    std::unique_ptr<NetSim> netsim;
    std::unique_ptr<Endpoint> endpoint;
    std::vector<Event> events;
};

class EndpointTest : public ::testing::Test {
  protected:
    static EndpointConfig host_config() {
        EndpointConfig c;
        c.accept_incoming = true;
        return c;
    }

    /// Advances time in `step` increments, stepping every peer each tick.
    void run(std::vector<Peer*> peers, platform::Duration duration, platform::Duration step = 5ms) {
        const auto end = clock.now() + duration;
        while (clock.now() < end) {
            clock.advance(step);
            for (auto* p : peers) {
                p->step(clock.now());
            }
        }
    }

    /// Runs until `done()` or `limit` passes. Returns whether done() held.
    template <typename Pred>
    bool run_until(std::vector<Peer*> peers, Pred done, platform::Duration limit,
                   platform::Duration step = 5ms) {
        const auto end = clock.now() + limit;
        while (clock.now() < end) {
            if (done()) {
                return true;
            }
            clock.advance(step);
            for (auto* p : peers) {
                p->step(clock.now());
            }
        }
        return done();
    }

    test::MemoryNetwork net;
    platform::FakeClock clock;
    Address host_addr = Address::from_octets(10, 0, 0, 1, 7777);
    Address client_addr = Address::from_octets(10, 0, 0, 2, 50000);
};

// --- connecting -----------------------------------------------------------------

// --- connection salt (PLANNING.md §3) -------------------------------------------

/// Regression (2026-12-16 review): a peer that crashed and restarted on the
/// same address used to have its new messages falsely acked by the old
/// connection's ack window and dropped as duplicates, forever.
TEST_F(EndpointTest, PeerRestartingOnSameAddressGetsAFreshConnection) {
    Peer host{net, host_addr, host_config()};
    auto client = std::make_unique<Peer>(net, client_addr, EndpointConfig{.salt_seed = 1});

    client->endpoint->connect(host_addr, clock.now());
    for (int i = 0; i < 10; ++i) {
        client->endpoint->send(host_addr, Channel::Reliable, kChat, test::bytes_of("old"),
                               clock.now());
    }
    run({&host, client.get()}, 1s);
    ASSERT_EQ(host.events_of<event::Message>().size(), 10U);

    // Crash without a Disconnect, and restart on the same port.
    client = std::make_unique<Peer>(net, client_addr, EndpointConfig{.salt_seed = 2});
    client->endpoint->connect(host_addr, clock.now());
    client->endpoint->send(host_addr, Channel::Reliable, kChat, test::bytes_of("new"), clock.now());

    const bool delivered = run_until(
        {&host, client.get()},
        [&] {
            const auto msgs = host.events_of<event::Message>();
            return msgs.size() == 11U && test::string_of(msgs.back().payload) == "new";
        },
        4s);
    EXPECT_TRUE(delivered);

    // The host saw the old connection end and a new one begin.
    const auto dc = host.events_of<event::Disconnected>();
    ASSERT_EQ(dc.size(), 1U);
    EXPECT_EQ(dc[0].reason, CloseReason::Replaced);
    EXPECT_EQ(host.events_of<event::Connected>().size(), 2U);
    EXPECT_EQ(host.endpoint->stats().replaced, 1U);
    EXPECT_EQ(client->endpoint->connection(host_addr)->reliable_pending(), 0U);
}

TEST_F(EndpointTest, PacketsWithTheWrongSaltAreDropped) {
    Peer host{net, host_addr, host_config()};
    Peer client{net, client_addr, {}};
    client.endpoint->connect(host_addr, clock.now());
    run({&host, &client}, 50ms);
    ASSERT_EQ(host.endpoint->connection_count(), 1U);

    // A forged packet from the client's address, with a guessed salt.
    const auto salt = host.endpoint->connection(client_addr)->salt();
    std::array<std::byte, wire::kHeaderSize + 2> buf{};
    wire::BufferWriter w{buf};
    wire::write_header(w, wire::PacketHeader{.type = std::to_underlying(ControlType::Disconnect),
                                             .salt = salt + 1});
    net.deliver(client_addr, host_addr, w.written());
    run({&host, &client}, 50ms);

    EXPECT_EQ(host.endpoint->connection_count(), 1U);  // the forged Disconnect did nothing
    EXPECT_EQ(host.endpoint->connection(client_addr)->stats().wrong_salt, 1U);
    EXPECT_TRUE(host.events_of<event::Disconnected>().empty());
}

TEST_F(EndpointTest, AForgedHelloCannotReplaceALivePlayer) {
    Peer host{net, host_addr, host_config()};
    Peer client{net, client_addr, {}};
    client.endpoint->connect(host_addr, clock.now());
    run({&host, &client}, 50ms);
    ASSERT_EQ(host.endpoint->connection_count(), 1U);

    // Someone forges Hellos with a fresh salt from the client's address,
    // for longer than the quiet window, while the real client keeps talking
    // (heartbeats, at least once a second).
    const auto salt = host.endpoint->connection(client_addr)->salt();
    std::array<std::byte, wire::kHeaderSize> buf{};
    wire::BufferWriter w{buf};
    wire::write_header(
        w, wire::PacketHeader{.type = std::to_underlying(ControlType::Hello), .salt = salt + 1});
    for (int i = 0; i < 40; ++i) {
        net.deliver(client_addr, host_addr, w.written());
        run({&host, &client}, 100ms);
    }

    EXPECT_TRUE(host.events_of<event::Disconnected>().empty()) << "the live player was knocked off";
    EXPECT_EQ(host.endpoint->connection(client_addr)->salt(), salt);
    EXPECT_EQ(host.endpoint->stats().replaced, 0U);
    EXPECT_EQ(host.endpoint->stats().replace_refused, 40U);
    EXPECT_TRUE(client.events_of<event::Disconnected>().empty());
}

TEST_F(EndpointTest, HelloWithoutASaltIsRefused) {
    Peer host{net, host_addr, host_config()};
    std::array<std::byte, wire::kHeaderSize> buf{};
    wire::BufferWriter w{buf};
    wire::write_header(w, wire::PacketHeader{.type = std::to_underlying(ControlType::Hello)});
    net.deliver(client_addr, host_addr, w.written());
    run({&host}, 10ms);
    EXPECT_EQ(host.endpoint->connection_count(), 0U);
    EXPECT_EQ(host.endpoint->stats().unknown_senders, 1U);
}

TEST_F(EndpointTest, EachConnectionGetsItsOwnNonZeroSalt) {
    Peer host{net, host_addr, host_config()};
    Peer a{net, client_addr, {}};
    Peer b{net, Address::from_octets(10, 0, 0, 3, 50000), {}};
    a.endpoint->connect(host_addr, clock.now());
    b.endpoint->connect(host_addr, clock.now());
    run({&host, &a, &b}, 50ms);

    const auto sa = a.endpoint->connection(host_addr)->salt();
    const auto sb = b.endpoint->connection(host_addr)->salt();
    EXPECT_NE(sa, 0U);
    EXPECT_NE(sb, 0U);
    EXPECT_NE(sa, sb);
    // The host adopted each client's salt.
    EXPECT_EQ(host.endpoint->connection(client_addr)->salt(), sa);
    EXPECT_EQ(host.endpoint->connection(b.addr)->salt(), sb);
}

TEST_F(EndpointTest, HandshakeEmitsConnectedOnBothSides) {
    Peer host{net, host_addr, host_config()};
    Peer client{net, client_addr, {}};

    ASSERT_TRUE(client.endpoint->connect(host_addr, clock.now()));
    run({&host, &client}, 50ms);

    ASSERT_EQ(host.events_of<event::Connected>().size(), 1U);
    EXPECT_EQ(host.events_of<event::Connected>()[0].peer, client_addr);
    ASSERT_EQ(client.events_of<event::Connected>().size(), 1U);
    EXPECT_EQ(client.events_of<event::Connected>()[0].peer, host_addr);
    EXPECT_EQ(host.endpoint->connection_count(), 1U);
}

TEST_F(EndpointTest, ConnectingTwiceIsRefused) {
    Peer client{net, client_addr, {}};
    EXPECT_TRUE(client.endpoint->connect(host_addr, clock.now()));
    EXPECT_FALSE(client.endpoint->connect(host_addr, clock.now()));
}

TEST_F(EndpointTest, NonAcceptingEndpointIgnoresHello) {
    Peer not_host{net, host_addr, {}};  // accept_incoming = false
    Peer client{net, client_addr, {}};

    client.endpoint->connect(host_addr, clock.now());
    run({&not_host, &client}, 5100ms, 50ms);

    EXPECT_EQ(not_host.endpoint->connection_count(), 0U);
    EXPECT_GT(not_host.endpoint->stats().unknown_senders, 0U);
    const auto dc = client.events_of<event::Disconnected>();
    ASSERT_EQ(dc.size(), 1U);
    EXPECT_EQ(dc[0].reason, CloseReason::ConnectTimeout);
}

TEST_F(EndpointTest, HostRefusesPeersBeyondMaxConnections) {
    auto config = host_config();
    config.max_connections = 1;
    Peer host{net, host_addr, config};
    Peer first{net, client_addr, {}};
    Peer second{net, Address::from_octets(10, 0, 0, 3, 50000), {}};

    first.endpoint->connect(host_addr, clock.now());
    second.endpoint->connect(host_addr, clock.now());
    run({&host, &first, &second}, 200ms);

    EXPECT_EQ(host.endpoint->connection_count(), 1U);
    EXPECT_EQ(first.events_of<event::Connected>().size(), 1U);
    EXPECT_TRUE(second.events_of<event::Connected>().empty());
}

// --- messaging ------------------------------------------------------------------

TEST_F(EndpointTest, MessagesFlowBothWaysOnBothChannels) {
    Peer host{net, host_addr, host_config()};
    Peer client{net, client_addr, {}};
    client.endpoint->connect(host_addr, clock.now());
    run({&host, &client}, 50ms);

    client.endpoint->send(host_addr, Channel::Reliable, kChat, test::bytes_of("hello host"),
                          clock.now());
    client.endpoint->send(host_addr, Channel::Unreliable, kMove, test::bytes({1, 2}), clock.now());
    host.endpoint->send(client_addr, Channel::Reliable, kChat, test::bytes_of("hello client"),
                        clock.now());
    run({&host, &client}, 50ms);

    const auto at_host = host.events_of<event::Message>();
    ASSERT_EQ(at_host.size(), 2U);
    EXPECT_EQ(at_host[0].from, client_addr);
    const auto chat = std::ranges::find(at_host, kChat, &event::Message::type);
    const auto move = std::ranges::find(at_host, kMove, &event::Message::type);
    ASSERT_NE(chat, at_host.end());
    ASSERT_NE(move, at_host.end());
    EXPECT_EQ(test::string_of(chat->payload), "hello host");
    EXPECT_EQ(chat->channel, Channel::Reliable);
    EXPECT_EQ(move->channel, Channel::Unreliable);

    const auto at_client = client.events_of<event::Message>();
    ASSERT_EQ(at_client.size(), 1U);
    EXPECT_EQ(test::string_of(at_client[0].payload), "hello client");
}

TEST_F(EndpointTest, SendToUnknownPeerFails) {
    Peer client{net, client_addr, {}};
    EXPECT_FALSE(client.endpoint->send(host_addr, Channel::Reliable, kChat, {}, clock.now()));
}

TEST_F(EndpointTest, RawPacketsBypassConnections) {
    Peer matchmaker{net, host_addr, {}};
    Peer client{net, client_addr, {}};

    EXPECT_TRUE(client.endpoint->send_raw(host_addr, kChat, test::bytes_of("LIST_LOBBIES")));
    EXPECT_FALSE(client.endpoint->send_raw(host_addr, kFirstUserType - 1, {}))
        << "reserved types are refused";
    run({&matchmaker, &client}, 10ms);

    const auto raw = matchmaker.events_of<event::RawPacket>();
    ASSERT_EQ(raw.size(), 1U);
    EXPECT_EQ(raw[0].from, client_addr);
    EXPECT_EQ(test::string_of(raw[0].payload), "LIST_LOBBIES");
    EXPECT_EQ(matchmaker.endpoint->connection_count(), 0U);
}

TEST_F(EndpointTest, RawHandlerSeesPacketsWithoutQueueingEvents) {
    Peer matchmaker{net, host_addr, {}};
    Peer client{net, client_addr, {}};
    std::vector<std::pair<Address, std::string>> seen;
    matchmaker.endpoint->set_raw_handler(
        [&](const Address& from, std::uint8_t type, std::span<const std::byte> payload) {
            EXPECT_EQ(type, kChat);
            seen.emplace_back(from, test::string_of(payload));
        });

    client.endpoint->send_raw(host_addr, kChat, test::bytes_of("one"));
    client.endpoint->send_raw(host_addr, kChat, test::bytes_of("two"));
    run({&matchmaker, &client}, 10ms);

    ASSERT_EQ(seen.size(), 2U);
    EXPECT_EQ(seen[0], (std::pair{client_addr, std::string{"one"}}));
    EXPECT_EQ(seen[1].second, "two");
    EXPECT_TRUE(matchmaker.events_of<event::RawPacket>().empty());
}

TEST_F(EndpointTest, GarbageAndOversizePacketsAreCountedAndIgnored) {
    Peer host{net, host_addr, host_config()};
    net.deliver(client_addr, host_addr, test::bytes({1, 2, 3}));
    net.deliver(client_addr, host_addr, test::bytes({0xFF, 0xFF, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0}));
    net.deliver(client_addr, host_addr, std::vector<std::byte>(wire::kMaxPacketSize + 1));
    run({&host}, 5ms);

    EXPECT_EQ(host.endpoint->stats().invalid_packets, 2U);
    EXPECT_EQ(host.endpoint->stats().oversize_packets, 1U);
    EXPECT_TRUE(host.events.empty());
}

// --- disconnects ----------------------------------------------------------------

TEST_F(EndpointTest, LocalDisconnectNotifiesRemote) {
    Peer host{net, host_addr, host_config()};
    Peer client{net, client_addr, {}};
    client.endpoint->connect(host_addr, clock.now());
    run({&host, &client}, 50ms);

    client.endpoint->disconnect(host_addr, clock.now());
    run({&host, &client}, 20ms);

    const auto dc = host.events_of<event::Disconnected>();
    ASSERT_EQ(dc.size(), 1U);
    EXPECT_EQ(dc[0].reason, CloseReason::RemoteClosed);
    EXPECT_TRUE(client.events_of<event::Disconnected>().empty()) << "no event for local disconnect";
    EXPECT_EQ(host.endpoint->connection_count(), 0U);
}

// Phase 2 exit criterion: a dead peer is detected within the 5 s timeout.
TEST_F(EndpointTest, SilentPeerTimesOutWithinFiveSeconds) {
    Peer host{net, host_addr, host_config()};
    Peer client{net, client_addr, {}};
    client.endpoint->connect(host_addr, clock.now());
    run({&host, &client}, 100ms);
    ASSERT_EQ(client.events_of<event::Connected>().size(), 1U);

    // The host process "dies": it stops running and its traffic vanishes.
    const auto died_at = clock.now();
    std::optional<platform::TimePoint> noticed_at;
    while (!noticed_at && clock.now() - died_at < 10s) {
        clock.advance(10ms);
        net.clear(host_addr);
        client.step(clock.now());
        if (!client.events_of<event::Disconnected>().empty()) {
            noticed_at = clock.now();
        }
    }
    ASSERT_TRUE(noticed_at.has_value());
    EXPECT_EQ(client.events_of<event::Disconnected>()[0].reason, CloseReason::Timeout);
    const auto detection = *noticed_at - died_at;
    EXPECT_GE(detection, platform::Duration{4s});
    EXPECT_LE(detection, platform::Duration{5s});
}

TEST_F(EndpointTest, HeartbeatsKeepAnIdleConnectionAlive) {
    Peer host{net, host_addr, host_config()};
    Peer client{net, client_addr, {}};
    client.endpoint->connect(host_addr, clock.now());
    run({&host, &client}, 30s, 20ms);

    EXPECT_TRUE(host.events_of<event::Disconnected>().empty());
    EXPECT_TRUE(client.events_of<event::Disconnected>().empty());
    // ~1 heartbeat per second each way, not a packet per tick.
    EXPECT_LT(client.io.sent(), 100U);
}

// --- the main Phase 2 exit criterion ---------------------------------------------

TEST_F(EndpointTest, ThousandReliableMessagesSurviveLossyReorderingNetwork) {
    // 30% loss each way, 20 ± 15 ms latency (reorders), 5% duplicates.
    const NetSimConfig bad_wifi{.loss = 0.30,
                                .latency = 20ms,
                                .jitter = 15ms,
                                .duplicate = 0.05,
                                .outgoing = true,
                                .incoming = false};
    auto host_sim = bad_wifi;
    host_sim.seed = 1;
    auto client_sim = bad_wifi;
    client_sim.seed = 2;

    Peer host{net, host_addr, host_config(), host_sim};
    Peer client{net, client_addr, {}, client_sim};

    client.endpoint->connect(host_addr, clock.now());
    ASSERT_TRUE(run_until(
        {&host, &client}, [&] { return !client.events_of<event::Connected>().empty(); }, 5s));

    constexpr std::uint32_t kCount = 1000;
    for (std::uint32_t i = 0; i < kCount; ++i) {
        std::array<std::byte, 4> payload{};
        wire::BufferWriter w{payload};
        w.write_u32(i);
        ASSERT_TRUE(
            client.endpoint->send(host_addr, Channel::Reliable, kChat, w.written(), clock.now()));
    }

    const bool all_arrived = run_until(
        {&host, &client}, [&] { return host.events_of<event::Message>().size() >= kCount; }, 120s);
    ASSERT_TRUE(all_arrived) << "only " << host.events_of<event::Message>().size() << " arrived";

    // Keep running a little: late duplicates must not produce extra deliveries.
    run({&host, &client}, 2s);

    const auto messages = host.events_of<event::Message>();
    ASSERT_EQ(messages.size(), kCount) << "each message exactly once";
    for (std::uint32_t i = 0; i < kCount; ++i) {
        wire::BufferReader r{messages[i].payload};
        ASSERT_EQ(r.read_u32(), i) << "out of order at position " << i;
    }

    // The network really was hostile, and the connection survived it.
    const auto dropped = host.netsim->stats().dropped + client.netsim->stats().dropped;
    const auto delivered = host.netsim->stats().delivered + client.netsim->stats().delivered;
    EXPECT_GT(static_cast<double>(dropped) / static_cast<double>(dropped + delivered), 0.2);
    EXPECT_GT(host.netsim->stats().duplicated + client.netsim->stats().duplicated, 0U);
    const auto* conn = client.endpoint->connection(host_addr);
    ASSERT_NE(conn, nullptr);
    EXPECT_GT(conn->stats().reliable_resent, 0U);
    EXPECT_EQ(conn->reliable_pending(), 0U);
    EXPECT_TRUE(host.events_of<event::Disconnected>().empty());
}

TEST_F(EndpointTest, RttTracksSimulatedLatency) {
    const NetSimConfig lag{.latency = 50ms, .outgoing = true, .incoming = false};
    Peer host{net, host_addr, host_config(), lag};
    Peer client{net, client_addr, {}, lag};
    client.endpoint->connect(host_addr, clock.now());

    // Steady traffic so acks flow continuously.
    for (int i = 0; i < 200; ++i) {
        run({&host, &client}, 10ms, 1ms);
        client.endpoint->send(host_addr, Channel::Unreliable, kMove, {}, clock.now());
    }
    const auto* conn = client.endpoint->connection(host_addr);
    ASSERT_NE(conn, nullptr);
    // 50 ms each way, plus up to one 1 ms step of processing delay per hop.
    EXPECT_NEAR(static_cast<double>(conn->rtt().count()), 101'000.0, 3'000.0);
}

}  // namespace
}  // namespace p2p::transport

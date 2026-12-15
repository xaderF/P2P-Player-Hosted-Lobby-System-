// End-to-end over real UDP sockets on 127.0.0.1, driven by a poll() loop
// with real time, the same way the applications will run.

#include <gtest/gtest.h>

#include <chrono>

#include "platform/clock.hpp"
#include "platform/poller.hpp"
#include "platform/udp_socket.hpp"
#include "support/memory_network.hpp"
#include "transport/endpoint.hpp"
#include "transport/net_sim.hpp"

namespace p2p::transport {
namespace {

using namespace std::chrono_literals;
using platform::Address;

constexpr std::uint8_t kChat = kFirstUserType;

struct SocketPeer {
    explicit SocketPeer(EndpointConfig config, std::optional<NetSimConfig> sim = std::nullopt)
        : socket{*platform::UdpSocket::bind(Address::loopback(0))},
          io{socket},
          netsim{sim ? std::make_unique<NetSim>(io, *sim) : nullptr},
          endpoint{netsim ? static_cast<PacketIo&>(*netsim) : io, config} {}

    Address address() const { return *socket.local_address(); }

    platform::UdpSocket socket;
    SocketIo io;
    std::unique_ptr<NetSim> netsim;
    Endpoint endpoint;
    std::vector<Event> events;
};

/// The application main loop in miniature: poll, receive, update, drain.
template <typename Pred>
bool loop_until(SocketPeer& a, SocketPeer& b, Pred done, std::chrono::milliseconds limit) {
    const platform::SteadyClock clock;
    platform::Poller poller;
    poller.add(a.socket.fd());
    poller.add(b.socket.fd());

    const auto deadline = clock.now() + limit;
    while (!done() && clock.now() < deadline) {
        if (!poller.wait(5ms)) {
            return false;
        }
        for (auto* p : {&a, &b}) {
            p->endpoint.receive_all(clock.now());
            p->endpoint.update(clock.now());
            for (auto& e : p->endpoint.drain_events()) {
                p->events.push_back(std::move(e));
            }
        }
    }
    return done();
}

std::size_t count_messages(const SocketPeer& p) {
    return static_cast<std::size_t>(std::ranges::count_if(
        p.events, [](const Event& e) { return std::holds_alternative<event::Message>(e); }));
}

bool has_connected(const SocketPeer& p) {
    return std::ranges::any_of(
        p.events, [](const Event& e) { return std::holds_alternative<event::Connected>(e); });
}

TEST(SocketEndpoint, ConnectAndChatOverLoopback) {
    SocketPeer host{{.accept_incoming = true}};
    SocketPeer client{{}};
    const platform::SteadyClock clock;

    ASSERT_TRUE(client.endpoint.connect(host.address(), clock.now()));
    ASSERT_TRUE(loop_until(host, client, [&] { return has_connected(client); }, 2000ms));

    client.endpoint.send(host.address(), Channel::Reliable, kChat, test::bytes_of("ping"),
                         clock.now());
    ASSERT_TRUE(loop_until(host, client, [&] { return count_messages(host) == 1; }, 2000ms));

    const auto& msg = std::get<event::Message>(host.events.back());
    EXPECT_EQ(test::string_of(msg.payload), "ping");
    EXPECT_EQ(msg.from, client.address());
}

TEST(SocketEndpoint, ReliableDeliveryUnderSimulatedLossOnRealSockets) {
    const NetSimConfig lossy{
        .loss = 0.2, .latency = 5ms, .jitter = 3ms, .outgoing = true, .incoming = false};
    auto host_sim = lossy;
    host_sim.seed = 11;
    SocketPeer host{{.accept_incoming = true}, host_sim};
    SocketPeer client{{}, lossy};
    const platform::SteadyClock clock;

    client.endpoint.connect(host.address(), clock.now());
    ASSERT_TRUE(loop_until(host, client, [&] { return has_connected(client); }, 3000ms));

    constexpr int kCount = 100;
    for (int i = 0; i < kCount; ++i) {
        client.endpoint.send(host.address(), Channel::Reliable, kChat, test::bytes({i}),
                             clock.now());
    }
    ASSERT_TRUE(loop_until(
        host, client, [&] { return count_messages(host) == kCount; }, 5000ms))
        << count_messages(host) << " of " << kCount << " arrived";

    int expected = 0;
    for (const auto& e : host.events) {
        if (const auto* m = std::get_if<event::Message>(&e)) {
            EXPECT_EQ(std::to_integer<int>(m->payload.at(0)), expected++);
        }
    }
}

}  // namespace
}  // namespace p2p::transport

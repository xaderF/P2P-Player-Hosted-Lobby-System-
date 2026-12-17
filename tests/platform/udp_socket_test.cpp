// Real sockets on 127.0.0.1 (no network access needed).

#include "platform/udp_socket.hpp"

#include <fcntl.h>

#include <gtest/gtest.h>

#include <array>
#include <chrono>

#include "platform/poller.hpp"
#include "support/memory_network.hpp"

namespace p2p::platform {
namespace {

using namespace std::chrono_literals;

UdpSocket bind_loopback() {
    auto socket = UdpSocket::bind(Address::loopback(0));
    EXPECT_TRUE(socket.has_value()) << socket.error().message();
    return std::move(*socket);
}

Address local(const UdpSocket& s) {
    auto address = s.local_address();
    EXPECT_TRUE(address.has_value());
    return *address;
}

TEST(UdpSocket, BindToPortZeroGetsAnEphemeralPort) {
    const auto socket = bind_loopback();
    const auto address = local(socket);
    EXPECT_EQ(address.ip(), Address::loopback(0).ip());
    EXPECT_NE(address.port(), 0);
}

TEST(UdpSocket, IsNonBlockingAndCloseOnExec) {
    const auto socket = bind_loopback();
    EXPECT_NE(::fcntl(socket.fd(), F_GETFL) & O_NONBLOCK, 0);
    EXPECT_NE(::fcntl(socket.fd(), F_GETFD) & FD_CLOEXEC, 0);
}

TEST(UdpSocket, BindingAPortInUseFails) {
    const auto first = bind_loopback();
    const auto second = UdpSocket::bind(local(first));
    EXPECT_FALSE(second.has_value());
}

TEST(UdpSocket, ReceiveWithNothingWaitingReturnsEmpty) {
    auto socket = bind_loopback();
    std::array<std::byte, 64> buffer{};
    const auto got = socket.recv_from(buffer);
    ASSERT_TRUE(got.has_value());
    EXPECT_FALSE(got->has_value());
}

TEST(UdpSocket, SendAndReceiveOverLoopback) {
    auto a = bind_loopback();
    auto b = bind_loopback();
    const auto payload = test::bytes_of("hello over udp");

    const auto sent = a.send_to(local(b), payload);
    ASSERT_TRUE(sent.has_value());
    EXPECT_EQ(*sent, payload.size());

    Poller poller;
    poller.add(b.fd());
    const auto ready = poller.wait(1000ms);
    ASSERT_TRUE(ready.has_value());
    ASSERT_EQ(*ready, 1U);
    EXPECT_TRUE(poller.is_ready(b.fd()));

    std::array<std::byte, 64> buffer{};
    const auto got = b.recv_from(buffer);
    ASSERT_TRUE(got.has_value());
    ASSERT_TRUE(got->has_value());
    EXPECT_EQ((*got)->from, local(a));
    EXPECT_EQ(test::string_of(std::span{buffer}.first((*got)->size)), "hello over udp");
}

TEST(UdpSocket, LocalAddressTowardLoopbackIsLoopback) {
    const auto local = local_address_toward(Address::loopback(9));
    ASSERT_TRUE(local.has_value()) << local.error().message();
    EXPECT_EQ(local->ip(), Address::loopback(0).ip());
}

/// Regression (2026-12-16 review): clients advertised 0.0.0.0:port as their
/// private address, which Puncher skips, so the same-LAN path never ran.
TEST(UdpSocket, PrivateCandidateReplacesTheWildcardIp) {
    const Address wildcard = Address::any(4321);
    const Address candidate = private_candidate(wildcard, Address::loopback(9000));
    EXPECT_NE(candidate.ip(), 0U);
    EXPECT_EQ(candidate.ip(), Address::loopback(0).ip());
    EXPECT_EQ(candidate.port(), 4321);
}

TEST(UdpSocket, PrivateCandidateKeepsASpecificBinding) {
    const Address bound = Address::from_octets(192, 168, 1, 5, 7777);
    EXPECT_EQ(private_candidate(bound, Address::loopback(9000)), bound);
}

TEST(Poller, TimesOutWhenNothingIsReadable) {
    const auto socket = bind_loopback();
    Poller poller;
    poller.add(socket.fd());
    poller.add(socket.fd());  // duplicate add is ignored

    const auto ready = poller.wait(10ms);
    ASSERT_TRUE(ready.has_value());
    EXPECT_EQ(*ready, 0U);
    EXPECT_FALSE(poller.is_ready(socket.fd()));
}

TEST(Poller, RemovedFdIsNotReported) {
    auto a = bind_loopback();
    auto b = bind_loopback();
    Poller poller;
    poller.add(b.fd());
    poller.remove(b.fd());

    ASSERT_TRUE(a.send_to(local(b), test::bytes({1})).has_value());
    const auto ready = poller.wait(10ms);
    ASSERT_TRUE(ready.has_value());
    EXPECT_EQ(*ready, 0U);
}

}  // namespace
}  // namespace p2p::platform

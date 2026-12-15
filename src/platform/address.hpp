#pragma once

// IPv4 address + UDP port, as a plain value type.
//
// Deliberately free of <netinet/in.h>: conversion to and from sockaddr_in
// happens inside udp_socket.cpp, so higher layers never see OS types.

#include <compare>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <optional>
#include <string>
#include <string_view>

namespace p2p::platform {

class Address {
  public:
    constexpr Address() noexcept = default;

    /// `ip` is in host byte order, e.g. 0x7F000001 for 127.0.0.1.
    constexpr Address(std::uint32_t ip, std::uint16_t port) noexcept : ip_{ip}, port_{port} {}

    static constexpr Address from_octets(std::uint8_t a, std::uint8_t b, std::uint8_t c,
                                         std::uint8_t d, std::uint16_t port) noexcept {
        return Address{(std::uint32_t{a} << 24U) | (std::uint32_t{b} << 16U) |
                           (std::uint32_t{c} << 8U) | std::uint32_t{d},
                       port};
    }

    /// 127.0.0.1:port
    static constexpr Address loopback(std::uint16_t port) noexcept {
        return from_octets(127, 0, 0, 1, port);
    }

    /// 0.0.0.0:port (bind to every interface)
    static constexpr Address any(std::uint16_t port) noexcept { return Address{0, port}; }

    /// Parses "a.b.c.d:port". Returns nullopt for anything else.
    static std::optional<Address> parse(std::string_view text);

    [[nodiscard]] constexpr std::uint32_t ip() const noexcept { return ip_; }
    [[nodiscard]] constexpr std::uint16_t port() const noexcept { return port_; }

    /// "a.b.c.d:port"
    [[nodiscard]] std::string to_string() const;

    friend constexpr auto operator<=>(const Address&, const Address&) noexcept = default;

  private:
    std::uint32_t ip_ = 0;
    std::uint16_t port_ = 0;
};

}  // namespace p2p::platform

template <>
struct std::hash<p2p::platform::Address> {
    std::size_t operator()(const p2p::platform::Address& a) const noexcept {
        return std::hash<std::uint64_t>{}((std::uint64_t{a.ip()} << 16U) | a.port());
    }
};

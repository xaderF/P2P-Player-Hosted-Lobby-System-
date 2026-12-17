#pragma once

// peer_client command-line options.

#include <cstdint>
#include <expected>
#include <optional>
#include <span>
#include <string>
#include <string_view>

#include "platform/address.hpp"
#include "transport/net_sim.hpp"

namespace p2p::client {

struct Options {
    bool help = false;
    bool version = false;
    bool headless = false;

    std::string name = "player";
    std::optional<std::uint16_t> port;  ///< Default: 7777 when --host, else any free port.

    bool host = false;                            ///< --host: host right away.
    std::optional<platform::Address> connect;     ///< --connect: join a host directly.
    std::optional<platform::Address> matchmaker;  ///< --matchmaker: lobby browser.
    std::string password;
    std::uint8_t max_players = 4;
    bool no_punch = false;  ///< --no-punch: always use the matchmaker relay.

    /// Set when any --simulate-* flag is given.
    std::optional<transport::NetSimConfig> simulate;
};

inline constexpr std::uint16_t kDefaultHostPort = 7777;

/// Parses argv (without the program name). Returns an error message for
/// the user on bad input.
std::expected<Options, std::string> parse_options(std::span<const std::string_view> args);

[[nodiscard]] std::string usage();

}  // namespace p2p::client

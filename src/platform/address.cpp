#include "platform/address.hpp"

#include <array>
#include <charconv>
#include <system_error>

namespace p2p::platform {

namespace {

/// Parses a decimal number in [0, max] that uses the whole of `text`.
template <typename T>
std::optional<T> parse_number(std::string_view text, T max) {
    if (text.empty() || text.size() > 5) {
        return std::nullopt;
    }
    unsigned value = 0;
    const auto* end = text.data() + text.size();
    const auto [ptr, ec] = std::from_chars(text.data(), end, value);
    if (ec != std::errc{} || ptr != end || value > max) {
        return std::nullopt;
    }
    return static_cast<T>(value);
}

}  // namespace

std::optional<Address> Address::parse(std::string_view text) {
    const auto colon = text.rfind(':');
    if (colon == std::string_view::npos) {
        return std::nullopt;
    }

    const auto port = parse_number<std::uint16_t>(text.substr(colon + 1), 65535);
    if (!port) {
        return std::nullopt;
    }

    // Strict dotted quad: exactly four decimal octets.
    std::string_view host = text.substr(0, colon);
    std::array<std::uint8_t, 4> octets{};
    for (std::size_t i = 0; i < octets.size(); ++i) {
        const auto dot = host.find('.');
        const bool last = (i == octets.size() - 1);
        if (last != (dot == std::string_view::npos)) {
            return std::nullopt;
        }
        const auto part = last ? host : host.substr(0, dot);
        const auto octet = parse_number<std::uint8_t>(part, 255);
        if (!octet) {
            return std::nullopt;
        }
        octets.at(i) = *octet;
        if (!last) {
            host.remove_prefix(dot + 1);
        }
    }

    return from_octets(octets[0], octets[1], octets[2], octets[3], *port);
}

std::string Address::to_string() const {
    std::string out;
    out.reserve(21);
    for (int shift = 24; shift >= 0; shift -= 8) {
        out += std::to_string((ip_ >> static_cast<unsigned>(shift)) & 0xFFU);
        out += (shift == 0) ? ':' : '.';
    }
    out += std::to_string(port_);
    return out;
}

}  // namespace p2p::platform

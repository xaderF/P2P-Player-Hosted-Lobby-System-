#include "client/options.hpp"

#include <charconv>

#include "protocol/codec.hpp"
#include "protocol/messages.hpp"

namespace p2p::client {

namespace {

template <typename T>
std::optional<T> parse_number(std::string_view text, T min, T max) {
    long long value = 0;
    const auto* end = text.data() + text.size();
    const auto [ptr, ec] = std::from_chars(text.data(), end, value);
    if (ec != std::errc{} || ptr != end || value < static_cast<long long>(min) ||
        value > static_cast<long long>(max)) {
        return std::nullopt;
    }
    return static_cast<T>(value);
}

}  // namespace

std::string usage() {
    return "usage: peer_client [--headless] [options]\n"
           "\n"
           "modes (pick at most one; default is the lobby browser):\n"
           "  --host                   host a lobby right away\n"
           "  --connect <ip:port>      join a host directly, without the matchmaker\n"
           "\n"
           "options:\n"
           "  --headless               text mode only, no window (builds without P2P_BUILD_UI "
           "need it)\n"
           "  --matchmaker <ip:port>   matchmaker for /list, /create, /join\n"
           "  --name <name>            your display name (default: player)\n"
           "  --port <n>               local UDP port (default: 7777 with --host, else any)\n"
           "  --password <pw>          lobby password (with --host or --connect)\n"
           "  --max-players <2-4>      lobby size when hosting (default: 4)\n"
           "  --no-punch               skip hole punching; always relay through the matchmaker\n"
           "  --simulate-loss <0-100>  drop this % of packets (each direction)\n"
           "  --simulate-lag <ms>      add this much one-way latency\n"
           "  --simulate-jitter <ms>   vary latency by up to ± this much\n"
           "  --help, --version\n";
}

std::expected<Options, std::string> parse_options(std::span<const std::string_view> args) {
    Options o;
    auto sim = [&o]() -> transport::NetSimConfig& {
        if (!o.simulate) {
            o.simulate.emplace();
        }
        return *o.simulate;
    };

    for (std::size_t i = 0; i < args.size(); ++i) {
        const std::string_view arg = args[i];
        auto value = [&]() -> std::expected<std::string_view, std::string> {
            if (i + 1 >= args.size()) {
                return std::unexpected(std::string{arg} + " needs a value");
            }
            return args[++i];
        };
        auto address = [&]() -> std::expected<platform::Address, std::string> {
            const auto v = value();
            if (!v) {
                return std::unexpected(v.error());
            }
            const auto a = platform::Address::parse(*v);
            if (!a) {
                return std::unexpected(std::string{arg} + ": expected ip:port, got '" +
                                       std::string{*v} + "'");
            }
            return *a;
        };
        auto number = [&]<typename T>(T min, T max) -> std::expected<T, std::string> {
            const auto v = value();
            if (!v) {
                return std::unexpected(v.error());
            }
            const auto n = parse_number<T>(*v, min, max);
            if (!n) {
                return std::unexpected(std::string{arg} + ": expected a number from " +
                                       std::to_string(min) + " to " + std::to_string(max));
            }
            return *n;
        };

        if (arg == "--help" || arg == "-h") {
            o.help = true;
        } else if (arg == "--version") {
            o.version = true;
        } else if (arg == "--headless") {
            o.headless = true;
        } else if (arg == "--host") {
            o.host = true;
        } else if (arg == "--no-punch") {
            o.no_punch = true;
        } else if (arg == "--connect") {
            const auto a = address();
            if (!a) return std::unexpected(a.error());
            o.connect = *a;
        } else if (arg == "--matchmaker") {
            const auto a = address();
            if (!a) return std::unexpected(a.error());
            o.matchmaker = *a;
        } else if (arg == "--name") {
            const auto v = value();
            if (!v) return std::unexpected(v.error());
            if (!protocol::is_valid_text(*v, protocol::kMaxPlayerName)) {
                return std::unexpected("--name: 1-" + std::to_string(protocol::kMaxPlayerName) +
                                       " printable characters");
            }
            o.name = std::string{*v};
        } else if (arg == "--port") {
            const auto n = number(std::uint16_t{0}, std::uint16_t{65535});
            if (!n) return std::unexpected(n.error());
            o.port = *n;
        } else if (arg == "--password") {
            const auto v = value();
            if (!v) return std::unexpected(v.error());
            o.password = std::string{*v};
        } else if (arg == "--max-players") {
            const auto n = number(protocol::kMinPlayers, protocol::kMaxPlayers);
            if (!n) return std::unexpected(n.error());
            o.max_players = *n;
        } else if (arg == "--simulate-loss") {
            const auto n = number(0, 100);
            if (!n) return std::unexpected(n.error());
            sim().loss = *n / 100.0;
        } else if (arg == "--simulate-lag") {
            const auto n = number(0, 10'000);
            if (!n) return std::unexpected(n.error());
            sim().latency = std::chrono::milliseconds{*n};
        } else if (arg == "--simulate-jitter") {
            const auto n = number(0, 10'000);
            if (!n) return std::unexpected(n.error());
            sim().jitter = std::chrono::milliseconds{*n};
        } else {
            return std::unexpected("unknown option '" + std::string{arg} + "'");
        }
    }

    if (o.host && o.connect) {
        return std::unexpected(std::string{"--host and --connect can't be combined"});
    }
    return o;
}

}  // namespace p2p::client

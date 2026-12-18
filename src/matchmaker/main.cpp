// matchmaker: lobby registry and NAT introduction server.
//
//   matchmaker --port 9000
//
// Single-threaded: one poll() loop over the UDP socket and a self-pipe that
// turns SIGINT/SIGTERM into a clean shutdown.

#include <csignal>
#include <cstdlib>
#include <iostream>
#include <random>
#include <span>
#include <string_view>

#include "matchmaker/matchmaker_server.hpp"
#include "p2p/version.hpp"
#include "platform/clock.hpp"
#include "platform/poller.hpp"
#include "platform/signal_pipe.hpp"
#include "platform/udp_socket.hpp"
#include "protocol/send.hpp"
#include "transport/endpoint.hpp"
#include "transport/packet_io.hpp"

namespace {

using namespace std::chrono_literals;
using namespace p2p;

constexpr std::uint16_t kDefaultPort = 9000;

void print_usage(std::ostream& out) {
    out << "usage: matchmaker [--port <n>]\n"
        << "\n"
        << "  --port <n>   UDP port to listen on (default: " << kDefaultPort << ")\n"
        << "  --help       show this message\n"
        << "  --version    print version and exit\n";
}

void log(std::string_view line) {
    std::cout << line << '\n' << std::flush;  // one line at a time: often tailed
}

int run(std::uint16_t port) {
    auto socket = platform::UdpSocket::bind(platform::Address::any(port));
    if (!socket) {
        std::cerr << "matchmaker: can't bind UDP port " << port << ": " << socket.error().message()
                  << "\n";
        return EXIT_FAILURE;
    }
    auto signals = platform::SignalPipe::create({SIGINT, SIGTERM});
    if (!signals) {
        std::cerr << "matchmaker: can't install signal handlers: " << signals.error().message()
                  << "\n";
        return EXIT_FAILURE;
    }

    transport::SocketIo io{*socket};
    // Connectionless only: the matchmaker never accepts connections.
    transport::Endpoint endpoint{io, transport::EndpointConfig{.accept_incoming = false}};

    matchmaker::MatchmakerServer server{
        matchmaker::MatchmakerConfig{},
        [&endpoint](const platform::Address& to, const protocol::Message& m) {
            protocol::send_raw(endpoint, to, m);
        },
        log, std::random_device{}()};
    server.set_raw_send(
        [&endpoint](const platform::Address& to, std::uint8_t type,
                    std::span<const std::byte> payload) { endpoint.send_raw(to, type, payload); });

    log("matchmaker " + std::string{p2p::kVersion} + " listening on UDP " +
        socket->local_address()->to_string());

    platform::Poller poller;
    poller.add(socket->fd());
    poller.add(signals->read_fd());

    const platform::SteadyClock clock;
    auto next_sweep = clock.now() + 1s;
    platform::TimePoint now = clock.now();

    // Every packet goes straight from the receive buffer to the server:
    // no event queue, no copy.
    endpoint.set_raw_handler([&server, &now](const platform::Address& from, std::uint8_t type,
                                             std::span<const std::byte> payload) {
        server.handle(from, type, payload, now);
    });

    for (;;) {
        if (!poller.wait(500ms)) {
            std::cerr << "matchmaker: poll failed\n";
            return EXIT_FAILURE;
        }
        now = clock.now();

        if (poller.is_ready(signals->read_fd()) && signals->drain() != 0) {
            log("shutting down (" + std::to_string(server.lobbies().size()) + " lobbies open, " +
                std::to_string(server.stats().requests) + " requests served)");
            return EXIT_SUCCESS;
        }

        endpoint.receive_all(now);

        if (now >= next_sweep) {
            server.sweep(now);
            next_sweep = now + 1s;
        }
    }
}

}  // namespace

int main(int argc, char** argv) {
    const std::span<char*> args{argv, static_cast<std::size_t>(argc)};
    std::uint16_t port = kDefaultPort;

    for (std::size_t i = 1; i < args.size(); ++i) {
        const std::string_view arg{args[i]};
        if (arg == "--help" || arg == "-h") {
            print_usage(std::cout);
            return EXIT_SUCCESS;
        }
        if (arg == "--version") {
            std::cout << "matchmaker " << p2p::kVersion << "\n";
            return EXIT_SUCCESS;
        }
        if (arg == "--port" && i + 1 < args.size()) {
            const auto parsed = platform::Address::parse(std::string{"0.0.0.0:"} + args[++i]);
            if (!parsed) {
                std::cerr << "matchmaker: --port expects a number from 0 to 65535\n";
                return 2;
            }
            port = parsed->port();
            continue;
        }
        std::cerr << "matchmaker: unknown option '" << arg << "'\n";
        print_usage(std::cerr);
        return 2;
    }
    return run(port);
}

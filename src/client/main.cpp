// peer_client: the player app. --headless is the text client; without it,
// builds configured with P2P_BUILD_UI open a raylib window showing the room
// (commands and chat still go through the terminal until Phase 7).
//
//   peer_client --headless --host --name alice
//   peer_client --headless --connect 127.0.0.1:7777 --name bob
//   peer_client --headless --matchmaker 127.0.0.1:9000 --name carol   (then /list, /join ...)

#include <unistd.h>

#include <csignal>
#include <cstdlib>
#include <iostream>
#include <memory>
#include <span>
#include <string_view>
#include <vector>

#include "client/app.hpp"
#include "client/options.hpp"
#include "client/relay_io.hpp"
#ifdef P2P_WITH_UI
#include "client/ui/window.hpp"
#endif
#include "p2p/version.hpp"
#include "platform/clock.hpp"
#include "platform/line_reader.hpp"
#include "platform/poller.hpp"
#include "platform/signal_pipe.hpp"
#include "platform/udp_socket.hpp"
#include "protocol/password.hpp"
#include "transport/endpoint.hpp"
#include "transport/net_sim.hpp"
#include "transport/packet_io.hpp"

namespace {

using namespace std::chrono_literals;
using namespace p2p;

void print(const client::LogLine& line) {
    switch (line.kind) {
        case client::LogLine::Kind::Chat:
            std::cout << line.text;
            break;
        case client::LogLine::Kind::Info:
            std::cout << "* " << line.text;
            break;
        case client::LogLine::Kind::Error:
            std::cout << "! " << line.text;
            break;
    }
    std::cout << std::endl;  // flush every line: output is often piped
}

#ifdef P2P_WITH_UI
/// The window's status bar: who we are, where we are, how the link is.
client::ui::Status status_of(client::App& app, const transport::Endpoint& endpoint,
                             const std::string& name) {
    client::ui::Status s{.title = name, .detail = {}, .in_room = app.in_room()};
    if (const auto* host = app.host_session()) {
        s.title += " - hosting, " + std::to_string(host->player_count()) + " in the room";
        s.detail = "you are the host";
    } else if (const auto* client = app.client_session()) {
        s.title += app.in_room() ? " - in the room" : " - connecting...";
        if (const auto* conn = endpoint.connection(client->host())) {
            const auto rtt =
                std::chrono::duration_cast<std::chrono::milliseconds>(conn->rtt()).count();
            s.detail = "rtt " + std::to_string(rtt) + " ms";
        }
    } else {
        s.title += app.state() == client::App::State::Punching ? " - punching through..."
                                                               : " - lobby browser";
    }
    return s;
}
#endif

int run(const client::Options& options) {
    const std::uint16_t port = options.port.value_or(options.host ? client::kDefaultHostPort : 0);
    auto socket = platform::UdpSocket::bind(platform::Address::any(port));
    if (!socket) {
        std::cerr << "peer_client: can't bind UDP port " << port << ": " << socket.error().message()
                  << "\n";
        return EXIT_FAILURE;
    }
    const auto local = socket->local_address();

    transport::SocketIo socket_io{*socket};
    std::unique_ptr<transport::NetSim> netsim;
    if (options.simulate) {
        netsim = std::make_unique<transport::NetSim>(socket_io, *options.simulate);
    }
    // Stack: socket → (NetSim) → RelayIo → Endpoint. RelayIo sits above the
    // simulator so relayed traffic is simulated too.
    client::RelayIo relay_io{netsim ? static_cast<transport::PacketIo&>(*netsim) : socket_io,
                             options.matchmaker};
    transport::Endpoint endpoint{relay_io};

    auto signals = platform::SignalPipe::create({SIGINT, SIGTERM});
    if (!signals) {
        std::cerr << "peer_client: can't install signal handlers: " << signals.error().message()
                  << "\n";
        return EXIT_FAILURE;
    }

    print({client::LogLine::Kind::Info, "peer_client " + std::string{p2p::kVersion} + " as '" +
                                            options.name + "' on UDP " + local->to_string()});
    if (options.simulate) {
        const auto& s = *options.simulate;
        print({client::LogLine::Kind::Info,
               "simulating " + std::to_string(static_cast<int>(s.loss * 100)) + "% loss, " +
                   std::to_string(
                       std::chrono::duration_cast<std::chrono::milliseconds>(s.latency).count()) +
                   " ms lag, ±" +
                   std::to_string(
                       std::chrono::duration_cast<std::chrono::milliseconds>(s.jitter).count()) +
                   " ms jitter"});
    }

    // What a peer on our LAN should dial: our real LAN IP, not 0.0.0.0.
    const auto private_address =
        options.matchmaker ? platform::private_candidate(*local, *options.matchmaker) : *local;

    const platform::SteadyClock clock;
    client::App app{endpoint,
                    client::AppConfig{.name = options.name,
                                      .matchmaker = options.matchmaker,
                                      .max_players = options.max_players,
                                      .private_address = private_address,
                                      .relay = &relay_io,
                                      .no_punch = options.no_punch},
                    print};

    const auto password = protocol::password_hash(options.password);
    if (options.host) {
        app.host(password, clock.now());
    } else if (options.connect) {
        app.connect(*options.connect, password, clock.now());
    } else if (options.matchmaker) {
        print({client::LogLine::Kind::Info,
               "lobby browser: /list, /create <name>, /join <id|name>, /help"});
    } else {
        print({client::LogLine::Kind::Error,
               "nothing to do: use --host, --connect, or --matchmaker"});
        return 2;
    }

    platform::LineReader input{STDIN_FILENO};
    platform::Poller poller;
    poller.add(socket->fd());
    poller.add(signals->read_fd());
    poller.add(input.fd());

    const bool gui = !options.headless;

    // One pass of the loop body, shared by both modes. Returns false to stop.
    auto pump = [&](std::chrono::milliseconds wait) {
        if (!poller.wait(wait)) {
            std::cerr << "peer_client: poll failed\n";
            return false;
        }
        const auto now = clock.now();

        if (poller.is_ready(signals->read_fd()) && signals->drain() != 0) {
            print({client::LogLine::Kind::Info, "interrupted; leaving"});
            app.shutdown(now);
            return false;
        }

        // Handle everything first and send last (PLANNING.md §2.4), so
        // replies go out in this pass with our acks piggybacked on them.
        endpoint.receive_all(now);
        for (const auto& event : endpoint.drain_events()) {
            app.on_event(event, now);
        }

        if (poller.is_ready(input.fd())) {
            for (const auto& line : input.read_available()) {
                app.handle_line(line, now);
            }
            if (input.eof()) {
                poller.remove(input.fd());
                if (!gui) {
                    app.shutdown(now);  // end of input, like Ctrl+D in a shell
                }
            }
        }

        app.tick(now);
        endpoint.update(now);
        // update() may have found timeouts: report them now, not next pass.
        for (const auto& event : endpoint.drain_events()) {
            app.on_event(event, now);
        }
        return !app.finished();
    };

    if (gui) {
#ifdef P2P_WITH_UI
        // raylib paces frames (60 fps), so poll without blocking.
        client::ui::open_window("peer_client - " + options.name);
        std::uint8_t held = 0;
        while (!client::ui::close_requested() && pump(0ms)) {
            const auto now = clock.now();
            if (const auto buttons = client::ui::held_buttons(); buttons != held) {
                held = buttons;
                app.set_buttons(held, now);
            }
            client::ui::draw_frame(app.room_view(now), status_of(app, endpoint, options.name));
        }
        if (!app.finished()) {
            app.shutdown(clock.now());  // window closed
        }
        client::ui::close_window();
#endif
    } else {
        // Sleep until a packet or keystroke arrives, or the transport next
        // has timed work (a resend, heartbeat, timeout or simulated delay).
        // App timers (matchmaker retries, join deadlines) are coarse, so a
        // 100 ms cap covers them.
        while (pump(client::poll_timeout(endpoint.next_deadline(), clock.now()))) {
        }
    }

    // Flush goodbyes (Leave, Disconnect, CloseLobby) that were just queued.
    endpoint.update(clock.now() + 1s);
    return EXIT_SUCCESS;
}

}  // namespace

int main(int argc, char** argv) {
    const std::span<char*> raw{argv, static_cast<std::size_t>(argc)};
    std::vector<std::string_view> args{raw.begin() + 1, raw.end()};

    const auto options = client::parse_options(args);
    if (!options) {
        std::cerr << "peer_client: " << options.error() << "\n\n" << client::usage();
        return 2;
    }
    if (options->help) {
        std::cout << client::usage();
        return EXIT_SUCCESS;
    }
    if (options->version) {
        std::cout << "peer_client " << p2p::kVersion << "\n";
        return EXIT_SUCCESS;
    }
#ifndef P2P_WITH_UI
    if (!options->headless) {
        std::cerr << "peer_client: this build has no window (configure with -DP2P_BUILD_UI=ON, "
                     "e.g. cmake --preset ui); run with --headless for now\n";
        return 2;
    }
#endif
    return run(*options);
}

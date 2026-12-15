// udp_echo: throwaway Phase 1 dev tool. Sends header-framed packets between
// two terminals to prove the socket and wire layers work end to end.
//
//   terminal 1:  udp_echo serve 9000
//   terminal 2:  udp_echo send 127.0.0.1:9000 "hello" 5

#include <array>
#include <charconv>
#include <chrono>
#include <cstdlib>
#include <iostream>
#include <optional>
#include <span>
#include <string>
#include <string_view>

#include "platform/address.hpp"
#include "platform/clock.hpp"
#include "platform/poller.hpp"
#include "platform/udp_socket.hpp"
#include "wire/buffer.hpp"
#include "wire/header.hpp"

namespace {

using namespace std::chrono_literals;
using p2p::platform::Address;
using p2p::platform::UdpSocket;

constexpr std::uint8_t kEchoType = 0x10;

void print_usage(std::ostream& out) {
    out << "usage: udp_echo serve <port>\n"
        << "       udp_echo send <ip:port> <message> [count]\n";
}

std::optional<unsigned> parse_unsigned(std::string_view text) {
    unsigned value = 0;
    const auto* end = text.data() + text.size();
    const auto [ptr, ec] = std::from_chars(text.data(), end, value);
    if (ec != std::errc{} || ptr != end) {
        return std::nullopt;
    }
    return value;
}

std::string as_text(std::span<const std::byte> data) {
    std::string out;
    for (auto b : data) {
        out.push_back(std::to_integer<char>(b));
    }
    return out;
}

int serve(std::uint16_t port) {
    std::cout << std::unitbuf;  // runs until killed: print each line immediately
    auto socket = UdpSocket::bind(Address::any(port));
    if (!socket) {
        std::cerr << "bind failed: " << socket.error().message() << "\n";
        return EXIT_FAILURE;
    }
    std::cout << "listening on " << socket->local_address()->to_string() << "\n";

    p2p::platform::Poller poller;
    poller.add(socket->fd());
    std::array<std::byte, p2p::wire::kMaxPacketSize> buffer{};

    for (;;) {
        if (!poller.wait(std::chrono::milliseconds{-1})) {
            return EXIT_FAILURE;
        }
        while (auto got = socket->recv_from(buffer)) {
            if (!*got) {
                break;
            }
            const auto packet = std::span{buffer}.first((*got)->size);
            p2p::wire::BufferReader reader{packet};
            const auto header = p2p::wire::read_header(reader);
            if (!header) {
                std::cout << (*got)->from.to_string() << "  dropped: not a P2 packet\n";
                continue;
            }
            std::cout << (*got)->from.to_string() << "  type=0x" << std::hex << int{header->type}
                      << std::dec << " seq=" << header->seq << " payload=\""
                      << as_text(reader.read_remaining()) << "\"\n";
            (void)socket->send_to((*got)->from, packet);  // echo it back unchanged
        }
    }
}

int send(const Address& to, std::string_view message, unsigned count) {
    auto socket = UdpSocket::bind(Address::any(0));
    if (!socket) {
        std::cerr << "bind failed: " << socket.error().message() << "\n";
        return EXIT_FAILURE;
    }
    p2p::platform::Poller poller;
    poller.add(socket->fd());
    const p2p::platform::SteadyClock clock;
    unsigned replies = 0;

    for (unsigned i = 0; i < count; ++i) {
        std::array<std::byte, p2p::wire::kMaxPacketSize> out{};
        p2p::wire::BufferWriter writer{out};
        p2p::wire::write_header(writer, {.type = kEchoType, .seq = static_cast<std::uint16_t>(i)});
        writer.write_bytes(std::as_bytes(std::span{message.data(), message.size()}));
        if (!writer.ok()) {
            std::cerr << "message too large\n";
            return EXIT_FAILURE;
        }

        const auto sent_at = clock.now();
        if (auto r = socket->send_to(to, writer.written()); !r) {
            std::cerr << "send failed: " << r.error().message() << "\n";
            return EXIT_FAILURE;
        }

        bool got_reply = false;
        while (!got_reply && clock.now() - sent_at < 1s) {
            (void)poller.wait(100ms);
            std::array<std::byte, p2p::wire::kMaxPacketSize> in{};
            auto got = socket->recv_from(in);
            if (!got || !*got) {
                continue;
            }
            p2p::wire::BufferReader reader{std::span{in}.first((*got)->size)};
            const auto header = p2p::wire::read_header(reader);
            if (header && header->seq == i) {
                const auto rtt =
                    std::chrono::duration_cast<std::chrono::microseconds>(clock.now() - sent_at);
                std::cout << "reply seq=" << header->seq << " rtt=" << rtt.count() << "us\n";
                got_reply = true;
                ++replies;
            }
        }
        if (!got_reply) {
            std::cout << "seq=" << i << " timed out\n";
        }
    }
    std::cout << replies << "/" << count << " replies\n";
    return replies == count ? EXIT_SUCCESS : EXIT_FAILURE;
}

}  // namespace

int main(int argc, char** argv) {
    const std::span<char*> args{argv, static_cast<std::size_t>(argc)};
    if (args.size() >= 2 &&
        (std::string_view{args[1]} == "--help" || std::string_view{args[1]} == "-h")) {
        print_usage(std::cout);
        return EXIT_SUCCESS;
    }
    if (args.size() == 3 && std::string_view{args[1]} == "serve") {
        const auto port = parse_unsigned(args[2]);
        if (port && *port <= 65535) {
            return serve(static_cast<std::uint16_t>(*port));
        }
    }
    if ((args.size() == 4 || args.size() == 5) && std::string_view{args[1]} == "send") {
        const auto to = Address::parse(args[2]);
        const auto count = args.size() == 5 ? parse_unsigned(args[4]) : std::optional<unsigned>{1};
        if (to && count) {
            return send(*to, args[3], *count);
        }
    }
    print_usage(std::cerr);
    return 2;
}

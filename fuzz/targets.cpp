#include "targets.hpp"

#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <deque>
#include <optional>
#include <utility>
#include <vector>

#include "protocol/codec.hpp"
#include "transport/connection.hpp"
#include "wire/buffer.hpp"
#include "wire/header.hpp"

namespace p2p::fuzz {

namespace {

[[noreturn]] void fail(const char* what) {
    static_cast<void>(std::fputs("fuzz invariant broken: ", stderr));
    static_cast<void>(std::fputs(what, stderr));
    static_cast<void>(std::fputs("\n", stderr));
    std::abort();
}

void check(bool ok, const char* what) {
    if (!ok) {
        fail(what);
    }
}

/// Reads the script a byte at a time; zeros once it runs out.
class Script {
  public:
    explicit Script(std::span<const std::byte> data) : data_{data} {}
    [[nodiscard]] bool done() const noexcept { return pos_ >= data_.size(); }
    std::uint8_t u8() noexcept {
        return pos_ < data_.size() ? std::to_integer<std::uint8_t>(data_[pos_++]) : 0;
    }
    std::uint16_t u16() noexcept {
        const auto hi = u8();
        return static_cast<std::uint16_t>((hi << 8U) | u8());
    }
    std::uint32_t u32() noexcept {
        const auto hi = u16();
        return (static_cast<std::uint32_t>(hi) << 16U) | u16();
    }
    std::span<const std::byte> bytes(std::size_t n) noexcept {
        n = std::min(n, data_.size() - std::min(pos_, data_.size()));
        const auto out = data_.subspan(std::min(pos_, data_.size()), n);
        pos_ += n;
        return out;
    }

  private:
    std::span<const std::byte> data_;
    std::size_t pos_ = 0;
};

}  // namespace

void decode(std::span<const std::byte> data) {
    if (data.empty()) {
        return;
    }
    const auto type = std::to_integer<std::uint8_t>(data[0]);
    const auto message = protocol::decode(type, data.subspan(1));
    if (!message) {
        return;
    }
    check(protocol::type_of(*message) == type, "decoded message has another type");
    const auto bytes = protocol::encode(*message);
    check(bytes.has_value(), "a decoded message doesn't re-encode");
    const auto again = protocol::decode(type, *bytes);
    check(again.has_value(), "a re-encoded message doesn't decode");
    check(*again == *message, "decode(encode(m)) != m");
}

void header(std::span<const std::byte> data) {
    wire::BufferReader reader{data};
    const auto parsed = wire::read_header(reader);
    if (!parsed) {
        return;
    }
    std::array<std::byte, wire::kHeaderSize> out{};
    wire::BufferWriter writer{out};
    wire::write_header(writer, *parsed);
    check(writer.written().size() == wire::kHeaderSize, "header size");
    check(std::ranges::equal(writer.written(), data.first(wire::kHeaderSize)),
          "write_header(read_header(b)) != b");
}

void connection(std::span<const std::byte> data) {
    using namespace std::chrono_literals;
    using transport::Connection;
    using transport::ConnectionState;

    Script script{data};
    const bool hostile = (script.u8() & 1U) != 0;
    constexpr std::uint32_t kSalt = 0x5EED;
    constexpr std::uint8_t kType = transport::kFirstUserType;

    struct Raw {
        wire::PacketHeader header;
        std::vector<std::byte> body;
    };
    std::deque<Raw> to_b;
    std::deque<Raw> to_a;
    const auto capture = [](std::deque<Raw>& q) {
        return [&q](std::span<const std::byte> p) {
            wire::BufferReader r{p};
            const auto h = wire::read_header(r);
            check(h.has_value(), "a connection sent a packet with a bad header");
            const auto body = r.read_remaining();
            q.push_back(Raw{*h, {body.begin(), body.end()}});
        };
    };

    platform::TimePoint now{};
    const transport::ConnectionConfig config;
    Connection a{platform::Address::loopback(2),
                 ConnectionState::Connecting,
                 config,
                 capture(to_b),
                 now,
                 kSalt};
    Connection b{platform::Address::loopback(1),
                 ConnectionState::Connected,
                 config,
                 capture(to_a),
                 now,
                 kSalt};

    std::uint32_t queued = 0;
    std::uint32_t delivered = 0;
    std::vector<transport::Delivery> out;
    const auto take_b = [&] {
        for (const auto& d : out) {
            if (d.channel != transport::Channel::Reliable || d.type != kType ||
                d.payload.size() != 4) {
                continue;
            }
            wire::BufferReader r{d.payload};
            const auto n = r.read_u32();
            if (!hostile) {
                check(n == delivered, "reliable delivery lost, duplicated or reordered");
            }
            ++delivered;
        }
        out.clear();
    };
    const auto send_one = [&](std::deque<Raw>& q, Connection& to, std::uint8_t how) {
        if (q.empty()) {
            return;
        }
        // how: bits 0-1 pick drop / deliver / duplicate / swap with next.
        Raw p = std::move(q.front());
        q.pop_front();
        switch (how & 3U) {
            case 0:
                break;  // lost
            case 1:
                to.on_packet(p.header, p.body, now, out);
                break;
            case 2:
                to.on_packet(p.header, p.body, now, out);
                to.on_packet(p.header, p.body, now, out);
                break;
            default:
                // Reordered: the packet behind it arrives first.
                if (!q.empty()) {
                    const Raw next = std::move(q.front());
                    q.pop_front();
                    to.on_packet(next.header, next.body, now, out);
                }
                to.on_packet(p.header, p.body, now, out);
                break;
        }
    };

    for (int ops = 0; ops < 2000 && !script.done(); ++ops) {
        switch (script.u8() % 8) {
            case 0: {
                std::array<std::byte, 4> payload{};
                wire::BufferWriter w{payload};
                w.write_u32(queued);
                if (a.queue_reliable(kType, w.written())) {
                    ++queued;
                }
                break;
            }
            case 1:
                a.update(now);
                break;
            case 2:
                b.update(now);
                break;
            case 3:
                send_one(to_b, b, script.u8());
                take_b();
                break;
            case 4:
                send_one(to_a, a, script.u8());
                out.clear();
                break;
            case 5:
                now += std::chrono::milliseconds{script.u8()};
                break;
            case 6:
                if (a.state() == ConnectionState::Connected) {
                    a.send_unreliable(kType + 1, script.bytes(script.u8() % 64), now);
                }
                break;
            default:
                if (hostile) {
                    // A packet from someone who knows the salt: any seq,
                    // ack, ack bits, flags, type and body.
                    const wire::PacketHeader h{.type = script.u8(),
                                               .flags = script.u8(),
                                               .seq = script.u16(),
                                               .ack = script.u16(),
                                               .ack_bits = script.u32(),
                                               .salt = kSalt,
                                               .ack_delay = script.u16()};
                    const auto body = script.bytes(script.u8());
                    (script.u8() & 1U) != 0 ? b.on_packet(h, body, now, out)
                                            : a.on_packet(h, body, now, out);
                    take_b();
                }
                break;
        }
        check(a.reliable_pending() <= config.max_reliable_queue,
              "a's pending queue grew unbounded");
        check(b.reliable_pending() <= config.max_reliable_queue,
              "b's pending queue grew unbounded");
    }

    // Heal: a perfect network for a while. On an honest network everything
    // queued must now arrive, exactly once, in order.
    if (hostile || a.state() != ConnectionState::Connected ||
        b.state() != ConnectionState::Connected) {
        return;
    }
    for (int i = 0; i < 400 && delivered < queued; ++i) {
        now += 20ms;
        a.update(now);
        b.update(now);
        while (!to_b.empty() || !to_a.empty()) {
            send_one(to_b, b, 1);
            take_b();
            send_one(to_a, a, 1);
            out.clear();
        }
        if (a.state() != ConnectionState::Connected) {
            return;  // timed out during the script's long silences: fine
        }
    }
    check(delivered == queued, "messages still missing after the network healed");
}

}  // namespace p2p::fuzz

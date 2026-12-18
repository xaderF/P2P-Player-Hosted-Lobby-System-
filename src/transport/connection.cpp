#include "transport/connection.hpp"

#include <algorithm>
#include <cassert>
#include <utility>

#include "wire/buffer.hpp"
#include "wire/seq.hpp"

namespace p2p::transport {

namespace {

/// A hold time as a header ack_delay: 100 µs units, saturating at "unknown".
std::uint16_t encode_ack_delay(platform::Duration held) noexcept {
    const auto units =
        std::chrono::duration_cast<std::chrono::microseconds>(held) / wire::kAckDelayUnit;
    if (units < 0) {
        return 0;
    }
    return std::cmp_greater_equal(units, wire::kAckDelayUnknown)
               ? wire::kAckDelayUnknown
               : static_cast<std::uint16_t>(units);
}

bool valid_user_message(std::uint8_t type, std::span<const std::byte> payload) {
    return type >= kFirstUserType && payload.size() <= kMaxPayloadSize;
}

}  // namespace

Connection::Connection(platform::Address peer, ConnectionState initial,
                       const ConnectionConfig& config, SendFn send, platform::TimePoint now,
                       std::uint32_t salt)
    : peer_{peer},
      salt_{salt},
      config_{config},
      send_{std::move(send)},
      state_{initial},
      created_at_{now},
      last_heard_{now} {
    // The receiver can only buffer kWindow messages ahead, so never have
    // more than that in flight.
    config_.max_reliable_in_flight =
        std::min<std::size_t>(config_.max_reliable_in_flight, ReliableReceiver::kWindow);
}

// ---------------------------------------------------------------------------
// Application side
// ---------------------------------------------------------------------------

bool Connection::queue_reliable(std::uint8_t type, std::span<const std::byte> payload) {
    if (state_ == ConnectionState::Closed || !valid_user_message(type, payload) ||
        pending_.size() >= config_.max_reliable_queue) {
        return false;
    }
    pending_.push_back(PendingReliable{
        .id = next_message_id_++,
        .type = type,
        .payload = {payload.begin(), payload.end()},
    });
    return true;
}

bool Connection::send_unreliable(std::uint8_t type, std::span<const std::byte> payload,
                                 platform::TimePoint now) {
    if (state_ != ConnectionState::Connected || !valid_user_message(type, payload)) {
        return false;
    }
    send_packet(type, payload, {}, now);
    return true;
}

void Connection::close(platform::TimePoint now) {
    if (state_ == ConnectionState::Closed) {
        return;
    }
    // Disconnect is unreliable (we are not waiting around for an ack), so
    // send a few copies. If all are lost the peer times out instead.
    for (int i = 0; i < kDisconnectRepeats; ++i) {
        send_control(ControlType::Disconnect, now);
    }
    close_with(CloseReason::LocalClosed);
}

// ---------------------------------------------------------------------------
// Transport side
// ---------------------------------------------------------------------------

void Connection::on_packet(const wire::PacketHeader& header, std::span<const std::byte> body,
                           platform::TimePoint now, std::vector<Delivery>& out) {
    if (state_ == ConnectionState::Closed) {
        return;
    }
    // Not for this connection: an old connection from the same address, or
    // a forgery. Drop it before it can touch acks, timers or the handshake.
    if (header.salt != salt_) {
        ++stats_.wrong_salt;
        return;
    }

    ++stats_.packets_received;
    stats_.bytes_received += wire::kHeaderSize + body.size();
    last_heard_ = now;
    if (received_.record(header.seq) && received_.ack() == header.seq) {
        newest_received_at_ = now;  // a new newest packet: its ack starts fresh
    }

    // Only some packets ask for a prompt ack. Unreliable data gets its
    // acks piggybacked on whatever we send next, and Ack packets are never
    // answered (otherwise two idle peers would ack each other's acks forever).
    const bool wants_ack = header.has(wire::flag::kReliable) ||
                           header.type == std::to_underlying(ControlType::Hello) ||
                           header.type == std::to_underlying(ControlType::KeepAlive);
    ack_pending_ = ack_pending_ || wants_ack;

    if (header.has(wire::flag::kHasAck)) {
        process_acks(header, now);
    }

    // Hearing anything at all from the peer completes the handshake.
    if (state_ == ConnectionState::Connecting) {
        state_ = ConnectionState::Connected;
    }

    if (header.type == std::to_underlying(ControlType::Bundle)) {
        // Several reliable messages; each goes through the receiver exactly
        // as if it had come alone. Stop at the first malformed entry.
        wire::BufferReader reader{body};
        while (reader.remaining() > 0) {
            const std::uint8_t type = reader.read_u8();
            const std::uint16_t id = reader.read_u16();
            const std::size_t length = reader.read_u16();
            const auto payload = reader.read_bytes(length);
            if (!reader.ok() || type < kFirstUserType || length > kMaxPayloadSize) {
                break;
            }
            if (reliable_rx_.receive(id, type, payload, out) ==
                ReliableReceiver::Result::Duplicate) {
                ++stats_.duplicates_dropped;
            }
        }
        return;
    }

    if (header.type < kFirstUserType) {
        if (header.type == std::to_underlying(ControlType::Disconnect)) {
            close_with(CloseReason::RemoteClosed);
        }
        // Hello and KeepAlive carry nothing beyond the header's acks.
        return;
    }

    if (header.has(wire::flag::kReliable)) {
        wire::BufferReader reader{body};
        const std::uint16_t id = reader.read_u16();
        const auto payload = reader.read_remaining();
        if (!reader.ok()) {
            return;  // truncated: no message id
        }
        if (reliable_rx_.receive(id, header.type, payload, out) ==
            ReliableReceiver::Result::Duplicate) {
            ++stats_.duplicates_dropped;
        }
        return;
    }

    // Unreliable, sequenced per type: drop anything not newer than the
    // newest of the same type.
    auto& last = last_unreliable_seq_.at(header.type);
    if (last && !wire::seq_greater_than(header.seq, *last)) {
        ++stats_.stale_dropped;
        return;
    }
    last = header.seq;
    out.push_back(Delivery{Channel::Unreliable, header.type, {body.begin(), body.end()}});
}

void Connection::update(platform::TimePoint now) {
    switch (state_) {
        case ConnectionState::Closed:
            return;

        case ConnectionState::Connecting:
            if (now - created_at_ >= config_.timeout) {
                close_with(CloseReason::ConnectTimeout);
                return;
            }
            if (!last_sent_ || now - *last_sent_ >= config_.hello_interval) {
                send_control(ControlType::Hello, now);
            }
            return;

        case ConnectionState::Connected:
            if (now - last_heard_ >= config_.timeout) {
                close_with(CloseReason::Timeout);
                return;
            }
            send_due_reliables(now);
            // Any packet sent above already carried our acks. Otherwise send
            // a heartbeat if we've been quiet (it carries acks too), or a
            // pure Ack if the peer is waiting for one.
            if (!last_sent_ || now - *last_sent_ >= config_.heartbeat_interval) {
                send_control(ControlType::KeepAlive, now);
            } else if (ack_pending_) {
                send_control(ControlType::Ack, now);
            }
            return;
    }
}

platform::TimePoint Connection::next_deadline() const {
    using platform::TimePoint;
    switch (state_) {
        case ConnectionState::Closed:
            return TimePoint::max();

        case ConnectionState::Connecting: {
            const auto hello = last_sent_ ? *last_sent_ + config_.hello_interval : TimePoint::min();
            return std::min(hello, created_at_ + config_.timeout);
        }

        case ConnectionState::Connected: {
            if (ack_pending_) {
                return TimePoint::min();
            }
            auto deadline = last_heard_ + config_.timeout;
            deadline = std::min(
                deadline, last_sent_ ? *last_sent_ + config_.heartbeat_interval : TimePoint::min());
            const std::size_t window = std::min(config_.max_reliable_in_flight, pending_.size());
            for (std::size_t i = 0; i < window; ++i) {
                const PendingReliable& msg = pending_[i];
                if (msg.acked) {
                    continue;
                }
                if (msg.send_count == 0) {
                    return TimePoint::min();  // queued, not sent yet
                }
                deadline = std::min(deadline, msg.last_sent + resend_interval(msg));
            }
            return deadline;
        }
    }
    return TimePoint::max();
}

// ---------------------------------------------------------------------------
// Internals
// ---------------------------------------------------------------------------

void Connection::send_packet(std::uint8_t type, std::span<const std::byte> body,
                             const CarriedIds& carried, platform::TimePoint now) {
    std::uint8_t flags = 0;
    if (received_.any()) {
        flags |= wire::flag::kHasAck;
    }
    if (carried.count > 0) {
        flags |= wire::flag::kReliable;
    }

    const wire::PacketHeader header{
        .type = type,
        .flags = flags,
        .seq = next_seq_,
        .ack = received_.ack(),
        .ack_bits = received_.ack_bits(),
        .salt = salt_,
        .ack_delay =
            received_.any() ? encode_ack_delay(now - newest_received_at_) : std::uint16_t{0},
    };

    std::array<std::byte, kMaxConnectionPacketSize> buffer{};
    wire::BufferWriter writer{buffer};
    wire::write_header(writer, header);
    writer.write_bytes(body);
    assert(writer.ok() && "payload size is validated before reaching send_packet");

    sent_.at(next_seq_ % kSentHistory) = SentPacket{
        .seq = next_seq_,
        .in_use = true,
        .acked = false,
        .sent_at = now,
        .message_ids = carried.ids,
        .message_count = carried.count,
    };
    ++next_seq_;
    last_sent_ = now;
    ack_pending_ = false;
    ++stats_.packets_sent;
    stats_.bytes_sent += writer.written().size();

    send_(writer.written());
}

void Connection::send_control(ControlType type, platform::TimePoint now) {
    send_packet(std::to_underlying(type), {}, {}, now);
}

void Connection::count_lost(std::uint16_t ack) {
    // Once the newest ack moves past seq + 32, the peer can never ack seq
    // again. If the last ack that covered seq still had it missing, it was
    // lost. Seqs the ack jumped straight past were never reported on at
    // all (unreliable traffic is acked only when the peer next sends
    // something), so they count as neither. At most 33 seqs per ack.
    constexpr std::uint16_t kWindow = 33;
    if (newest_ack_ && !wire::seq_greater_than(ack, *newest_ack_)) {
        return;
    }
    const std::uint16_t from = newest_ack_ ? static_cast<std::uint16_t>(*newest_ack_ - kWindow + 1)
                                           : static_cast<std::uint16_t>(ack - kWindow + 1);
    const auto distance = static_cast<std::uint16_t>(ack - (newest_ack_ ? *newest_ack_ : ack));
    newest_ack_ = ack;
    if (distance == 0) {
        return;
    }
    const std::uint16_t steps = std::min(distance, kWindow);
    for (std::uint16_t k = 0; k < steps; ++k) {
        const auto seq = static_cast<std::uint16_t>(from + k);
        const SentPacket& sent = sent_.at(seq % kSentHistory);
        if (sent.in_use && sent.seq == seq && !sent.acked) {
            ++stats_.packets_lost;
        }
    }
}

void Connection::process_acks(const wire::PacketHeader& header, platform::TimePoint now) {
    // Bit 0 of the walk is `ack` itself; bit i (i >= 1) is ack_bits bit i-1.
    for (unsigned i = 0; i <= 32; ++i) {
        if (i > 0 && (header.ack_bits & (1U << (i - 1U))) == 0) {
            continue;
        }
        const auto seq = static_cast<std::uint16_t>(header.ack - i);
        SentPacket& sent = sent_.at(seq % kSentHistory);
        if (!sent.in_use || sent.seq != seq || sent.acked) {
            continue;
        }
        sent.acked = true;
        ++stats_.packets_acked;
        // Sample RTT only from the newest acked packet. Older ones in the
        // bitfield may have waited for a later packet to carry their ack,
        // which would inflate the estimate. Even the newest may have waited
        // (its prompt ack was lost and a heartbeat carried it a second
        // later), so take off the time the peer says it held the ack.
        if (i == 0 && header.ack_delay != wire::kAckDelayUnknown) {
            const auto held = header.ack_delay * wire::kAckDelayUnit;
            const auto elapsed = now - sent.sent_at;
            rtt_.add_sample(std::max(platform::Duration::zero(), elapsed - held));
        }
        for (std::uint8_t m = 0; m < sent.message_count; ++m) {
            mark_reliable_acked(sent.message_ids.at(m));
        }
    }
    count_lost(header.ack);
}

void Connection::mark_reliable_acked(std::uint16_t id) {
    if (pending_.empty()) {
        return;
    }
    // pending_ holds consecutive ids starting at the front, so the message
    // sits at a fixed offset from the front.
    const std::size_t index = static_cast<std::uint16_t>(id - pending_.front().id);
    if (index >= pending_.size() || pending_[index].id != id || pending_[index].acked) {
        return;
    }
    pending_[index].acked = true;
    ++stats_.reliable_acked;
    while (!pending_.empty() && pending_.front().acked) {
        pending_.pop_front();
    }
}

void Connection::send_due_reliables(platform::TimePoint now) {
    // Everything due goes out together: consecutive due messages share a
    // packet (a Bundle) while they fit. A join's CONNECT_ACCEPT and
    // LOBBY_STATE, or a burst of chat, then cost one packet and one ack
    // instead of one each, and can't arrive half-delivered.
    std::array<PendingReliable*, ReliableReceiver::kWindow> due{};
    std::size_t due_count = 0;
    const std::size_t window = std::min(config_.max_reliable_in_flight, pending_.size());
    for (std::size_t i = 0; i < window && due_count < due.size(); ++i) {
        PendingReliable& msg = pending_[i];
        if (msg.acked) {
            continue;
        }
        if (msg.send_count > 0 && now - msg.last_sent < resend_interval(msg)) {
            continue;
        }
        due.at(due_count++) = &msg;
    }

    constexpr std::size_t kMaxBody = kMaxConnectionPacketSize - wire::kHeaderSize;
    std::size_t group_start = 0;
    std::size_t group_bytes = 0;
    for (std::size_t i = 0; i < due_count; ++i) {
        const std::size_t entry = kBundleEntryOverhead + due.at(i)->payload.size();
        const std::size_t count = i - group_start;
        if (count > 0 && (group_bytes + entry > kMaxBody || count >= kMaxBundleMessages)) {
            send_reliable_group(std::span{due}.subspan(group_start, count), now);
            group_start = i;
            group_bytes = 0;
        }
        group_bytes += entry;
    }
    if (due_count > group_start) {
        send_reliable_group(std::span{due}.subspan(group_start, due_count - group_start), now);
    }
}

void Connection::send_reliable_group(std::span<PendingReliable* const> group,
                                     platform::TimePoint now) {
    std::array<std::byte, kMaxConnectionPacketSize - wire::kHeaderSize> body{};
    wire::BufferWriter writer{body};
    CarriedIds carried;
    std::uint8_t type = 0;
    if (group.size() == 1) {
        // Alone: the plain format (no per-entry overhead), so even a
        // maximum-size message fits.
        const PendingReliable& msg = *group.front();
        writer.write_u16(msg.id);
        writer.write_bytes(msg.payload);
        type = msg.type;
    } else {
        for (const PendingReliable* msg : group) {
            writer.write_u8(msg->type);
            writer.write_u16(msg->id);
            writer.write_u16(static_cast<std::uint16_t>(msg->payload.size()));
            writer.write_bytes(msg->payload);
        }
        type = std::to_underlying(ControlType::Bundle);
        ++stats_.bundles_sent;
        stats_.messages_bundled += group.size();
    }
    assert(writer.ok() && "groups are sized to fit one packet");
    for (const PendingReliable* msg : group) {
        carried.ids.at(carried.count++) = msg->id;
    }

    // Each transmission gets a fresh packet seq; message ids stay the same
    // so the receiver can de-duplicate.
    send_packet(type, writer.written(), carried, now);
    for (PendingReliable* msg : group) {
        if (msg->send_count == 0) {
            ++stats_.reliable_sent;
        } else {
            ++stats_.reliable_resent;
        }
        msg->last_sent = now;
        ++msg->send_count;
    }
}

platform::Duration Connection::resend_interval(const PendingReliable& msg) const noexcept {
    // The RTT timeout (mean + 4 × deviation) absorbs jitter; the floor
    // avoids hammering the peer on very fast links. Each resend doubles the
    // wait (exponential backoff) up to the ceiling, but the ceiling never
    // cuts below the base timeout itself: on a slow link that would resend
    // every message before its ack had time to come back.
    const auto base = std::clamp(rtt_.timeout(), config_.min_resend_interval,
                                 std::max(config_.min_resend_interval, config_.max_resend_base));
    const auto ceiling = std::max(base, config_.max_resend_interval);
    auto interval = base;
    for (std::uint32_t i = 1; i < msg.send_count && interval < ceiling; ++i) {
        interval *= 2;
    }
    return std::min(interval, ceiling);
}

void Connection::close_with(CloseReason reason) noexcept {
    state_ = ConnectionState::Closed;
    close_reason_ = reason;
}

}  // namespace p2p::transport

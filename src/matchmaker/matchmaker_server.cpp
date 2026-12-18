#include "matchmaker/matchmaker_server.hpp"

#include <algorithm>
#include <array>
#include <string>
#include <utility>
#include <variant>

#include "protocol/codec.hpp"
#include "transport/types.hpp"
#include "wire/buffer.hpp"
#include "wire/header.hpp"

namespace p2p::matchmaker {

using protocol::MmErrorCode;

MatchmakerServer::MatchmakerServer(MatchmakerConfig config, SendFn send, LogFn log,
                                   std::uint32_t seed)
    : config_{config},
      send_{std::move(send)},
      log_{std::move(log)},
      registry_{seed},
      limiter_{config.rate},
      heartbeat_limiter_{config.heartbeat_rate},
      relay_limiter_{config.relay_rate},
      join_limiter_{config.join_rate} {}

void MatchmakerServer::handle(const platform::Address& from, std::uint8_t type,
                              std::span<const std::byte> payload, platform::TimePoint now) {
    if (type == std::to_underlying(protocol::MessageType::Relay)) {
        relay(from, payload, now);  // separate path and budget: it's bulk traffic
        return;
    }

    ++stats_.requests;
    const bool heartbeat = type == std::to_underlying(protocol::MessageType::MmHeartbeat);
    if (!(heartbeat ? heartbeat_limiter_ : limiter_).allow(from.ip(), now)) {
        ++stats_.rate_limited;
        return;  // silently: never amplify traffic towards a flooder
    }

    const auto message = protocol::decode(type, payload);
    if (!message) {
        ++stats_.invalid;
        return;
    }

    std::visit(
        [&](const auto& m) {
            using T = std::decay_t<decltype(m)>;
            if constexpr (std::is_same_v<T, protocol::CreateLobby> ||
                          std::is_same_v<T, protocol::MmHeartbeat> ||
                          std::is_same_v<T, protocol::JoinLobby>) {
                on(from, m, now);
            } else if constexpr (std::is_same_v<T, protocol::ListLobbies> ||
                                 std::is_same_v<T, protocol::CloseLobby>) {
                on(from, m);
            } else {
                ++stats_.invalid;  // a valid message, but not one clients send here
            }
        },
        *message);
}

void MatchmakerServer::sweep(platform::TimePoint now) {
    for (const auto& lobby : registry_.expire(now, config_.lobby_ttl)) {
        log("lobby " + std::to_string(lobby.id) + " '" + lobby.name + "' expired (no heartbeat)");
    }
    limiter_.prune(now);
    heartbeat_limiter_.prune(now);
    relay_limiter_.prune(now);
    join_limiter_.prune(now);
    std::erase_if(relay_pairs_,
                  [&](const auto& entry) { return now - entry.second >= config_.relay_idle_ttl; });

    // One line a minute: enough to watch a deployed server with `tail`.
    // Counters are per interval, so a spike stands out.
    if (config_.stats_interval > platform::Duration::zero()) {
        if (!last_stats_log_) {
            last_stats_log_ = now;
        } else if (now - *last_stats_log_ >= config_.stats_interval) {
            const auto& a = stats_at_last_log_;
            const auto& b = stats_;
            log("stats: " + std::to_string(registry_.size()) + " lobbies, " +
                std::to_string(relay_pairs_.size()) + " relay pairs; last " +
                std::to_string(
                    std::chrono::duration_cast<std::chrono::seconds>(now - *last_stats_log_)
                        .count()) +
                " s: " + std::to_string(b.requests - a.requests) + " requests, " +
                std::to_string(b.rate_limited - a.rate_limited) + " rate-limited, " +
                std::to_string(b.invalid - a.invalid) + " invalid, " +
                std::to_string(b.relayed - a.relayed) + " relayed, " +
                std::to_string(b.relay_denied - a.relay_denied) + " relay denied, " +
                std::to_string(b.joins_limited - a.joins_limited) + " joins limited, " +
                std::to_string(b.bad_token - a.bad_token) + " bad tokens");
            last_stats_log_ = now;
            stats_at_last_log_ = stats_;
        }
    }
}

void MatchmakerServer::on(const platform::Address& from, const protocol::CreateLobby& m,
                          platform::TimePoint now) {
    // One lobby per host address. A repeated CREATE with the same name is a
    // retry (the reply was lost): answer with the same lobby. A different
    // name replaces the host's old lobby.
    if (Lobby* existing = registry_.find_by_host(from)) {
        if (existing->name == m.name) {
            existing->last_heartbeat = now;
            send_(from, protocol::LobbyCreated{.request_id = m.request_id,
                                               .lobby_id = existing->id,
                                               .token = existing->token});
            return;
        }
        registry_.remove(existing->id);
    }

    if (registry_.size() >= config_.max_lobbies ||
        registry_.count_by_ip(from.ip()) >= config_.max_lobbies_per_ip) {
        error(from, m.request_id, MmErrorCode::ServerFull);
        return;
    }

    const Lobby& lobby = registry_.add(Lobby{
        .name = m.name,
        .host_public = from,
        .host_private = m.private_address,
        .max_players = m.max_players,
        .player_count = 1,
        .password_hash = m.password_hash,
        .last_heartbeat = now,
    });
    log("lobby " + std::to_string(lobby.id) + " '" + lobby.name + "' created by " +
        from.to_string() + (lobby.password_hash != 0 ? " (password)" : ""));
    send_(from, protocol::LobbyCreated{
                    .request_id = m.request_id, .lobby_id = lobby.id, .token = lobby.token});
}

void MatchmakerServer::on(const platform::Address& from, const protocol::ListLobbies& m) {
    const auto page = registry_.list(m.search, m.page, protocol::kLobbyPageSize);
    protocol::LobbyList reply{.request_id = m.request_id,
                              .page = page.page,
                              .page_count = page.page_count,
                              .lobbies = {}};
    for (const Lobby* lobby : page.lobbies) {
        reply.lobbies.push_back(protocol::LobbySummary{
            .lobby_id = lobby->id,
            .name = lobby->name,
            .players = lobby->player_count,
            .max_players = lobby->max_players,
            .locked = lobby->password_hash != 0,
        });
    }
    send_(from, reply);
}

void MatchmakerServer::on(const platform::Address& from, const protocol::JoinLobby& m,
                          platform::TimePoint now) {
    const Lobby* lobby = registry_.find(m.lobby_id);
    if (lobby == nullptr) {
        error(from, m.request_id, MmErrorCode::LobbyNotFound);
        return;
    }
    if (lobby->host_public == from) {
        error(from, m.request_id, MmErrorCode::InvalidRequest);  // joining your own lobby
        return;
    }
    if (lobby->player_count >= lobby->max_players) {
        error(from, m.request_id, MmErrorCode::LobbyFull);
        return;
    }
    if (lobby->password_hash != m.password_hash) {
        error(from, m.request_id, MmErrorCode::WrongPassword);
        return;
    }
    if (!join_limiter_.allow(lobby->id, now)) {
        ++stats_.joins_limited;
        return;  // silently, like any rate limit; an honest joiner retries
    }

    // Tell each side about the other at the same moment, so both can start
    // sending towards each other at once (the basis of hole punching).
    send_(from, protocol::Introduce{
                    .request_id = m.request_id,
                    .lobby_id = lobby->id,
                    .peer_is_host = true,
                    .peer_public = lobby->host_public,
                    .peer_private = lobby->host_private,
                });
    // The joiner retries JOIN if its copy is lost, but nobody retries the
    // host's: without it the host never probes, its router drops the
    // joiner's probes, and one lost packet forces the relay. Send a few
    // copies; the host treats repeats as the same introduction.
    const protocol::Introduce to_host{
        .request_id = 0,
        .lobby_id = lobby->id,
        .peer_is_host = false,
        .peer_public = from,
        .peer_private = m.private_address,
    };
    for (int i = 0; i < kHostIntroduceCopies; ++i) {
        send_(lobby->host_public, to_host);
    }
    log(from.to_string() + " joining lobby " + std::to_string(lobby->id) + " '" + lobby->name +
        "'");
    // If hole punching fails, these two may relay through us.
    allow_relay(from, lobby->host_public, now);
}

void MatchmakerServer::relay(const platform::Address& from, std::span<const std::byte> payload,
                             platform::TimePoint now) {
    if (!relay_limiter_.allow(from.ip(), now)) {
        ++stats_.relay_denied;
        return;
    }
    // The hot path: parse the 6-byte peer address in place, check the
    // inner packet's size (the rules protocol::valid(RelayPacket) applies),
    // and forward the bytes with the address rewritten. No decode into a
    // vector and re-encode, which cost two allocations and three copies
    // per relayed packet.
    wire::BufferReader reader{payload};
    const auto ip = reader.read_u32();
    const auto port = reader.read_u16();
    const auto inner = reader.read_remaining();
    if (!reader.ok() || port == 0 || inner.size() < wire::kHeaderSize ||
        inner.size() > transport::kMaxConnectionPacketSize) {
        ++stats_.invalid;
        return;
    }
    const platform::Address to{ip, port};
    // Only between peers we introduced: otherwise the relay would be an
    // open proxy that hides an attacker's address.
    const auto it = relay_pairs_.find(make_pair(from, to));
    if (it == relay_pairs_.end()) {
        ++stats_.relay_denied;
        return;
    }
    it->second = now;
    ++stats_.relayed;

    // The receiver needs to know who it came from.
    std::array<std::byte, transport::kMaxRawPayloadSize> out{};
    wire::BufferWriter writer{out};
    writer.write_u32(from.ip());
    writer.write_u16(from.port());
    writer.write_bytes(inner);
    if (raw_send_) {
        raw_send_(to, std::to_underlying(protocol::MessageType::Relay), writer.written());
    } else {
        send_(to, protocol::RelayPacket{.peer = from, .packet = {inner.begin(), inner.end()}});
    }
}

MatchmakerServer::Pair MatchmakerServer::make_pair(const platform::Address& a,
                                                   const platform::Address& b) {
    return a < b ? Pair{a, b} : Pair{b, a};  // unordered: either side may send
}

void MatchmakerServer::allow_relay(const platform::Address& a, const platform::Address& b,
                                   platform::TimePoint now) {
    if (relay_pairs_.size() >= config_.max_relay_pairs && !relay_pairs_.contains(make_pair(a, b))) {
        // Full: drop the stalest pair rather than refuse the new one.
        const auto oldest = std::ranges::min_element(
            relay_pairs_, [](const auto& x, const auto& y) { return x.second < y.second; });
        relay_pairs_.erase(oldest);
    }
    relay_pairs_[make_pair(a, b)] = now;
}

void MatchmakerServer::on(const platform::Address& from, const protocol::MmHeartbeat& m,
                          platform::TimePoint now) {
    Lobby* lobby = registry_.find(m.lobby_id);
    if (lobby == nullptr || lobby->host_public != from) {
        // Unknown (expired, or the matchmaker restarted): tell the host so
        // it can register again.
        error(from, 0, MmErrorCode::LobbyNotFound);
        return;
    }
    if (lobby->token != m.token) {
        // Right lobby and address but no proof: spoofed. Drop silently; an
        // error reply would only make the real host re-register.
        ++stats_.bad_token;
        return;
    }
    lobby->last_heartbeat = now;
    lobby->player_count = m.player_count;
    lobby->unlisted = m.unlisted;
}

void MatchmakerServer::on(const platform::Address& from, const protocol::CloseLobby& m) {
    const Lobby* lobby = registry_.find(m.lobby_id);
    if (lobby == nullptr || lobby->host_public != from) {
        return;
    }
    if (lobby->token != m.token) {
        ++stats_.bad_token;
        return;
    }
    log("lobby " + std::to_string(lobby->id) + " '" + lobby->name + "' closed by host");
    registry_.remove(m.lobby_id);
}

void MatchmakerServer::error(const platform::Address& to, std::uint16_t request_id,
                             MmErrorCode code) {
    send_(to, protocol::MmError{.request_id = request_id, .code = code});
}

void MatchmakerServer::log(const std::string& line) const {
    if (log_) {
        log_(line);
    }
}

}  // namespace p2p::matchmaker

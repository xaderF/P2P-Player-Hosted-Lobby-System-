#include "matchmaker/matchmaker_server.hpp"

#include <string>
#include <utility>
#include <variant>

#include "protocol/codec.hpp"

namespace p2p::matchmaker {

using protocol::MmErrorCode;

MatchmakerServer::MatchmakerServer(MatchmakerConfig config, SendFn send, LogFn log,
                                   std::uint32_t seed)
    : config_{config},
      send_{std::move(send)},
      log_{std::move(log)},
      registry_{seed},
      limiter_{config.rate} {}

void MatchmakerServer::handle(const platform::Address& from, std::uint8_t type,
                              std::span<const std::byte> payload, platform::TimePoint now) {
    ++stats_.requests;
    if (!limiter_.allow(from.ip(), now)) {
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
                          std::is_same_v<T, protocol::MmHeartbeat>) {
                on(from, m, now);
            } else if constexpr (std::is_same_v<T, protocol::ListLobbies> ||
                                 std::is_same_v<T, protocol::JoinLobby> ||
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
}

void MatchmakerServer::on(const platform::Address& from, const protocol::CreateLobby& m,
                          platform::TimePoint now) {
    // One lobby per host address. A repeated CREATE with the same name is a
    // retry (the reply was lost): answer with the same lobby. A different
    // name replaces the host's old lobby.
    if (Lobby* existing = registry_.find_by_host(from)) {
        if (existing->name == m.name) {
            existing->last_heartbeat = now;
            send_(from,
                  protocol::LobbyCreated{.request_id = m.request_id, .lobby_id = existing->id});
            return;
        }
        registry_.remove(existing->id);
    }

    if (registry_.size() >= config_.max_lobbies) {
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
    send_(from, protocol::LobbyCreated{.request_id = m.request_id, .lobby_id = lobby.id});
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

void MatchmakerServer::on(const platform::Address& from, const protocol::JoinLobby& m) {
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

    // Tell each side about the other at the same moment, so both can start
    // sending towards each other at once (the basis of hole punching).
    send_(from, protocol::Introduce{
                    .request_id = m.request_id,
                    .lobby_id = lobby->id,
                    .peer_is_host = true,
                    .peer_public = lobby->host_public,
                    .peer_private = lobby->host_private,
                });
    send_(lobby->host_public, protocol::Introduce{
                                  .request_id = 0,
                                  .lobby_id = lobby->id,
                                  .peer_is_host = false,
                                  .peer_public = from,
                                  .peer_private = m.private_address,
                              });
    log(from.to_string() + " joining lobby " + std::to_string(lobby->id) + " '" + lobby->name +
        "'");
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
    lobby->last_heartbeat = now;
    lobby->player_count = m.player_count;
}

void MatchmakerServer::on(const platform::Address& from, const protocol::CloseLobby& m) {
    const Lobby* lobby = registry_.find(m.lobby_id);
    if (lobby != nullptr && lobby->host_public == from) {
        log("lobby " + std::to_string(lobby->id) + " '" + lobby->name + "' closed by host");
        registry_.remove(m.lobby_id);
    }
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

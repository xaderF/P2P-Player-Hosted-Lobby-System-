#include "client/matchmaker_client.hpp"

#include <utility>

#include "client/text.hpp"
#include "protocol/codec.hpp"
#include "protocol/send.hpp"

namespace p2p::client {

MatchmakerClient::MatchmakerClient(transport::Endpoint& endpoint, platform::Address server,
                                   Config config)
    : endpoint_{endpoint}, server_{server}, config_{config} {}

void MatchmakerClient::create(std::string name, std::uint8_t max_players,
                              std::uint32_t password_hash, platform::Address private_address,
                              platform::TimePoint now) {
    start(Request::Create,
          protocol::CreateLobby{.name = std::move(name),
                                .max_players = max_players,
                                .password_hash = password_hash,
                                .private_address = private_address},
          now);
}

void MatchmakerClient::list(std::string search, std::uint8_t page, platform::TimePoint now) {
    start(Request::List, protocol::ListLobbies{.search = std::move(search), .page = page}, now);
}

void MatchmakerClient::join(std::uint32_t lobby_id, std::uint32_t password_hash,
                            platform::Address private_address, platform::TimePoint now) {
    start(Request::Join,
          protocol::JoinLobby{.lobby_id = lobby_id,
                              .password_hash = password_hash,
                              .private_address = private_address},
          now);
}

void MatchmakerClient::close_lobby() {
    if (!hosted_) {
        return;
    }
    for (int i = 0; i < 2; ++i) {
        protocol::send_raw(endpoint_, server_,
                           protocol::CloseLobby{.lobby_id = *hosted_, .token = token_});
    }
    hosted_.reset();
    last_heartbeat_.reset();
}

void MatchmakerClient::start(Request kind, protocol::Message message, platform::TimePoint now) {
    const std::uint16_t id = next_request_id_++;
    if (next_request_id_ == 0) {
        next_request_id_ = 1;  // 0 means "not a reply to a request"
    }
    std::visit(
        [id](auto& m) {
            if constexpr (requires { m.request_id; }) {
                m.request_id = id;
            }
        },
        message);

    if (!protocol::send_raw(endpoint_, server_, message)) {
        results_.emplace_back(Failed{
            kind, "invalid request"});  // NOLINT(modernize-use-emplace): a variant needs the type
        return;
    }
    // A new request of the same kind supersedes the old one: its reply, if
    // it ever arrives, no longer matches and is ignored.
    slot(kind) =
        Pending{.request_id = id, .message = std::move(message), .last_sent = now, .attempts = 1};
}

void MatchmakerClient::cancel(Request kind) {
    if (kind != Request::Heartbeat) {
        slot(kind).reset();
    }
}

std::optional<MatchmakerClient::Pending>& MatchmakerClient::slot(Request kind) {
    return pending_.at(static_cast<std::size_t>(std::to_underlying(kind)));
}

bool MatchmakerClient::complete(Request kind, std::uint16_t request_id) {
    auto& pending = slot(kind);
    if (!pending || pending->request_id != request_id) {
        return false;
    }
    pending.reset();
    return true;
}

void MatchmakerClient::on_raw(const transport::event::RawPacket& packet) {
    if (packet.from != server_) {
        return;
    }
    const auto decoded = protocol::decode(packet.type, packet.payload);
    if (!decoded) {
        return;
    }

    std::visit([this](const auto& m) { on_reply(m); }, *decoded);
}

void MatchmakerClient::on_reply(const protocol::LobbyCreated& m) {
    if (complete(Request::Create, m.request_id)) {
        hosted_ = m.lobby_id;
        token_ = m.token;
        // Heartbeat at the next tick, not a second from now: the new
        // listing says 1 player until then, which is wrong when re-listing
        // a lobby that already has players (after a matchmaker restart).
        last_heartbeat_.reset();
        results_.emplace_back(Created{m.lobby_id});
    }
}

void MatchmakerClient::on_reply(const protocol::LobbyList& m) {
    if (complete(Request::List, m.request_id)) {
        results_.emplace_back(Listed{m});
    }
}

void MatchmakerClient::on_reply(const protocol::Introduce& m) {
    if (!m.peer_is_host) {
        // To us as host: someone is joining. Only meaningful for our lobby.
        if (hosted_ == m.lobby_id) {
            results_.emplace_back(Introduced{m});
        }
    } else if (complete(Request::Join, m.request_id)) {
        results_.emplace_back(Introduced{m});
    }
}

void MatchmakerClient::on_reply(const protocol::MmError& m) {
    if (m.request_id == 0) {
        // Heartbeat for a lobby the matchmaker no longer knows.
        if (hosted_) {
            hosted_.reset();
            results_.emplace_back(Failed{Request::Heartbeat, describe(m.code)});
        }
        return;
    }
    for (const auto kind : {Request::Create, Request::List, Request::Join}) {
        if (complete(kind, m.request_id)) {
            results_.emplace_back(Failed{kind, describe(m.code)});
        }
    }
}

void MatchmakerClient::tick(platform::TimePoint now) {
    for (const auto kind : {Request::Create, Request::List, Request::Join}) {
        auto& pending = slot(kind);
        if (!pending || now - pending->last_sent < config_.retry_interval) {
            continue;
        }
        if (pending->attempts >= config_.max_attempts) {
            pending.reset();
            results_.emplace_back(
                Failed{kind, "matchmaker not responding"});  // NOLINT(modernize-use-emplace)
            continue;
        }
        protocol::send_raw(endpoint_, server_, pending->message);
        pending->last_sent = now;
        ++pending->attempts;
    }

    if (hosted_ && (!last_heartbeat_ || now - *last_heartbeat_ >= config_.heartbeat_interval)) {
        protocol::send_raw(endpoint_, server_,
                           protocol::MmHeartbeat{.lobby_id = *hosted_,
                                                 .token = token_,
                                                 .player_count = player_count_,
                                                 .unlisted = unlisted_});
        last_heartbeat_ = now;
    }
}

std::vector<MatchmakerClient::Result> MatchmakerClient::drain() {
    return std::exchange(results_, {});
}

}  // namespace p2p::client

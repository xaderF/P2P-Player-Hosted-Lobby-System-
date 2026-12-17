#include "client/lobby_model.hpp"

#include <algorithm>
#include <cctype>
#include <utility>

namespace p2p::client {

namespace {

bool iequals(std::string_view a, std::string_view b) {
    return std::ranges::equal(a, b, [](char x, char y) {
        return std::tolower(static_cast<unsigned char>(x)) ==
               std::tolower(static_cast<unsigned char>(y));
    });
}

/// Cuts `text` to at most `max` bytes without splitting a UTF-8 sequence.
std::string_view cut_utf8(std::string_view text, std::size_t max) {
    if (text.size() <= max) {
        return text;
    }
    std::size_t end = max;
    // Back up over continuation bytes (10xxxxxx) to a character boundary.
    while (end > 0 && (static_cast<unsigned char>(text[end]) & 0xC0U) == 0x80U) {
        --end;
    }
    return text.substr(0, end);
}

}  // namespace

LobbyModel::LobbyModel(std::uint8_t host_id, std::string host_name, std::uint8_t max_players)
    : host_id_{host_id}, max_players_{max_players} {
    members_.push_back(Member{.player_id = host_id, .name = std::move(host_name), .ready = false});
}

LobbyModel LobbyModel::from_message(const protocol::LobbyState& state) {
    LobbyModel m;
    m.host_id_ = state.host_id;
    m.max_players_ = state.max_players;
    m.private_ = state.is_private;
    m.phase_ = state.phase;
    m.members_ = state.members;  // the codec checked: sorted, unique, host present
    return m;
}

protocol::LobbyState LobbyModel::to_message() const {
    return protocol::LobbyState{.host_id = host_id_,
                                .max_players = max_players_,
                                .is_private = private_,
                                .phase = phase_,
                                .members = members_};
}

bool LobbyModel::add(std::uint8_t id, std::string name) {
    if (full() || find(id) != nullptr) {
        return false;
    }
    const auto at = std::ranges::upper_bound(members_, id, {}, &Member::player_id);
    members_.insert(at, Member{.player_id = id, .name = std::move(name), .ready = false});
    return true;
}

bool LobbyModel::remove(std::uint8_t id) {
    if (id == host_id_) {
        return false;
    }
    return std::erase_if(members_, [id](const Member& m) { return m.player_id == id; }) > 0;
}

const LobbyModel::Member* LobbyModel::find(std::uint8_t id) const {
    const auto it = std::ranges::find(members_, id, &Member::player_id);
    return it == members_.end() ? nullptr : &*it;
}

LobbyModel::Member* LobbyModel::find_mutable(std::uint8_t id) {
    const auto it = std::ranges::find(members_, id, &Member::player_id);
    return it == members_.end() ? nullptr : &*it;
}

const LobbyModel::Member* LobbyModel::find_by_name(std::string_view name) const {
    const auto it =
        std::ranges::find_if(members_, [&](const Member& m) { return iequals(m.name, name); });
    return it == members_.end() ? nullptr : &*it;
}

std::string LobbyModel::unique_name(std::string_view wanted) const {
    if (find_by_name(wanted) == nullptr) {
        return std::string{wanted};
    }
    for (int n = 2;; ++n) {
        const std::string suffix = "#" + std::to_string(n);
        std::string candidate{cut_utf8(wanted, protocol::kMaxPlayerName - suffix.size())};
        candidate += suffix;
        if (find_by_name(candidate) == nullptr) {
            return candidate;  // at most kMaxPlayers names exist, so this ends by #5
        }
    }
}

bool LobbyModel::set_ready(std::uint8_t id, bool ready) {
    Member* m = find_mutable(id);
    if (m == nullptr || id == host_id_ || phase_ != Phase::Waiting || m->ready == ready) {
        return false;
    }
    m->ready = ready;
    return true;
}

bool LobbyModel::all_ready() const {
    return std::ranges::all_of(
        members_, [this](const Member& m) { return m.player_id == host_id_ || m.ready; });
}

bool LobbyModel::start() {
    if (!can_start()) {
        return false;
    }
    phase_ = Phase::Playing;
    return true;
}

bool LobbyModel::reset() {
    if (phase_ != Phase::Playing) {
        return false;
    }
    phase_ = Phase::Waiting;
    for (auto& m : members_) {
        m.ready = false;
    }
    return true;
}

}  // namespace p2p::client

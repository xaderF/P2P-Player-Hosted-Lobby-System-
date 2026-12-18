#include "matchmaker/lobby_registry.hpp"

#include <algorithm>
#include <cctype>
#include <limits>

namespace p2p::matchmaker {

namespace {

char lower(char c) {
    return static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
}

bool contains_ci(std::string_view haystack, std::string_view needle) {
    if (needle.empty()) {
        return true;
    }
    const auto found =
        std::ranges::search(haystack, needle, [](char a, char b) { return lower(a) == lower(b); });
    return !found.empty();
}

}  // namespace

namespace {

std::uint64_t random_token() {
    // Not rng_: that mt19937 has a 32-bit seed and its output is public
    // (lobby ids), so its later values can be predicted. random_device reads
    // the OS source (getrandom / arc4random) on Linux and macOS.
    thread_local std::random_device os_random;
    std::uint64_t token = 0;
    while (token == 0) {
        token = (std::uint64_t{os_random()} << 32U) | os_random();
    }
    return token;
}

}  // namespace

const Lobby& LobbyRegistry::add(Lobby lobby) {
    std::uniform_int_distribution<std::uint32_t> dist{1, std::numeric_limits<std::uint32_t>::max()};
    do {
        lobby.id = dist(rng_);
    } while (lobbies_.contains(lobby.id));
    lobby.token = random_token();
    const auto id = lobby.id;
    return lobbies_.emplace(id, std::move(lobby)).first->second;
}

Lobby* LobbyRegistry::find(std::uint32_t id) {
    const auto it = lobbies_.find(id);
    return it == lobbies_.end() ? nullptr : &it->second;
}

std::size_t LobbyRegistry::count_by_ip(std::uint32_t ip) const {
    return static_cast<std::size_t>(std::ranges::count_if(
        lobbies_, [ip](const auto& entry) { return entry.second.host_public.ip() == ip; }));
}

Lobby* LobbyRegistry::find_by_host(const platform::Address& host_public) {
    for (auto& [id, lobby] : lobbies_) {
        if (lobby.host_public == host_public) {
            return &lobby;
        }
    }
    return nullptr;
}

bool LobbyRegistry::remove(std::uint32_t id) {
    return lobbies_.erase(id) > 0;
}

LobbyRegistry::Page LobbyRegistry::list(std::string_view search, std::uint8_t page,
                                        std::size_t page_size) const {
    std::vector<const Lobby*> matches;
    for (const auto& [id, lobby] : lobbies_) {
        if (!lobby.unlisted && contains_ci(lobby.name, search)) {
            matches.push_back(&lobby);
        }
    }
    std::ranges::sort(matches, [](const Lobby* a, const Lobby* b) {
        return a->name != b->name ? a->name < b->name : a->id < b->id;
    });

    Page result;
    result.page = page;
    const std::size_t pages = page_size == 0 ? 0 : (matches.size() + page_size - 1) / page_size;
    result.page_count = static_cast<std::uint8_t>(std::min<std::size_t>(pages, 255));

    const std::size_t begin = std::size_t{page} * page_size;
    if (begin < matches.size()) {
        const std::size_t end = std::min(begin + page_size, matches.size());
        result.lobbies.assign(matches.begin() + static_cast<std::ptrdiff_t>(begin),
                              matches.begin() + static_cast<std::ptrdiff_t>(end));
    }
    return result;
}

std::vector<Lobby> LobbyRegistry::expire(platform::TimePoint now, platform::Duration ttl) {
    std::vector<Lobby> removed;
    for (auto it = lobbies_.begin(); it != lobbies_.end();) {
        if (now - it->second.last_heartbeat >= ttl) {
            removed.push_back(std::move(it->second));
            it = lobbies_.erase(it);
        } else {
            ++it;
        }
    }
    return removed;
}

}  // namespace p2p::matchmaker

#pragma once

// In-memory table of open lobbies.

#include <cstddef>
#include <cstdint>
#include <map>
#include <optional>
#include <random>
#include <string>
#include <string_view>
#include <vector>

#include "platform/address.hpp"
#include "platform/clock.hpp"

namespace p2p::matchmaker {

struct Lobby {
    std::uint32_t id = 0;
    std::string name{};
    platform::Address host_public{};   ///< Where the host's packets come from.
    platform::Address host_private{};  ///< What the host reports as its LAN address.
    std::uint8_t max_players = 0;
    std::uint8_t player_count = 1;
    std::uint32_t password_hash = 0;  ///< 0 = open.
    bool unlisted = false;            ///< Private: joinable by id, not listed.
    platform::TimePoint last_heartbeat{};
    /// Secret the host must echo in HEARTBEAT and CLOSE_LOBBY. Set by
    /// LobbyRegistry::add from the OS random source.
    std::uint64_t token = 0;
};

class LobbyRegistry {
  public:
    struct Page {
        std::vector<const Lobby*> lobbies;
        std::uint8_t page = 0;
        std::uint8_t page_count = 0;
    };

    explicit LobbyRegistry(std::uint32_t seed) : rng_{seed} {}

    /// Adds a lobby with a fresh random id (never 0, never reused while live).
    /// `lobby.id` is ignored. Returns the stored lobby.
    const Lobby& add(Lobby lobby);

    [[nodiscard]] Lobby* find(std::uint32_t id);
    [[nodiscard]] Lobby* find_by_host(const platform::Address& host_public);
    /// Lobbies hosted from this IP, on any port.
    [[nodiscard]] std::size_t count_by_ip(std::uint32_t ip) const;
    bool remove(std::uint32_t id);

    /// Listed lobbies (not `unlisted`) whose name contains `search` (ASCII
    /// case-insensitive), sorted
    /// by name then id, split into pages of `page_size`. An out-of-range
    /// page returns an empty list with the real page_count.
    [[nodiscard]] Page list(std::string_view search, std::uint8_t page,
                            std::size_t page_size) const;

    /// Removes lobbies whose last heartbeat is older than `ttl`. Returns
    /// the removed lobbies (for logging).
    std::vector<Lobby> expire(platform::TimePoint now, platform::Duration ttl);

    [[nodiscard]] std::size_t size() const noexcept { return lobbies_.size(); }

  private:
    std::map<std::uint32_t, Lobby> lobbies_;
    std::mt19937 rng_;
};

}  // namespace p2p::matchmaker

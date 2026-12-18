#pragma once

// UDP hole punching towards one introduced peer (PLANNING.md §3, NAT
// traversal flow).
//
// Both sides send PUNCH probes to every candidate address of the other
// (public as the matchmaker saw it, and private for the same-LAN case)
// every 50 ms. Outgoing probes open our NAT for the peer's replies. Each
// side answers the other's probes with a reply; the first reply that
// arrives from a candidate proves that path works in both directions (a
// bare probe only proves theirs reaches us). If no reply arrives within
// 3 s, the caller falls back to the relay.

#include <algorithm>
#include <cstdint>
#include <optional>
#include <vector>

#include "platform/address.hpp"
#include "platform/clock.hpp"
#include "protocol/messages.hpp"
#include "transport/endpoint.hpp"

namespace p2p::client {

struct PuncherConfig {
    platform::Duration interval = std::chrono::milliseconds{50};
    platform::Duration timeout = std::chrono::seconds{3};
};

class Puncher {
  public:
    enum class Status : std::uint8_t { Punching, Direct, TimedOut };

    /// Candidates are deduplicated; unusable ones (port 0, or ip 0.0.0.0)
    /// are skipped.
    Puncher(transport::Endpoint& endpoint, std::uint32_t lobby_id,
            const std::vector<platform::Address>& candidates, platform::TimePoint now,
            PuncherConfig config = {});

    /// Sends due probes and checks the deadline.
    void tick(platform::TimePoint now);
    /// When tick() next has work (a probe or the timeout); max() once done.
    [[nodiscard]] platform::TimePoint next_deadline() const noexcept {
        return status_ == Status::Punching ? std::min(next_probe_, deadline_)
                                           : platform::TimePoint::max();
    }

    /// Feed every Punch; returns true if it was for this puncher.
    bool on_punch(const platform::Address& from, const protocol::Punch& punch);

    [[nodiscard]] Status status() const noexcept { return status_; }
    /// The address that answered (when Direct).
    [[nodiscard]] const std::optional<platform::Address>& direct() const noexcept {
        return direct_;
    }
    [[nodiscard]] const std::vector<platform::Address>& candidates() const noexcept {
        return candidates_;
    }
    [[nodiscard]] bool is_candidate(const platform::Address& addr) const;
    [[nodiscard]] int probes_sent() const noexcept { return probes_sent_; }

  private:
    void probe_all(bool reply);

    transport::Endpoint& endpoint_;
    std::uint32_t lobby_id_;
    std::vector<platform::Address> candidates_;
    PuncherConfig config_;
    platform::TimePoint deadline_;
    platform::TimePoint next_probe_;
    Status status_ = Status::Punching;
    std::optional<platform::Address> direct_;
    int probes_sent_ = 0;
};

}  // namespace p2p::client

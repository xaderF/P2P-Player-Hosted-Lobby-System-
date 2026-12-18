#pragma once

// Chat rate limiting: a token bucket per player.
//
// Two copies of the same rule run on purpose. The client paces its own
// lines (kClientChatLimit), so an honest player hears "slow down" at once
// instead of having lines silently dropped later. The host enforces a
// looser one (kHostChatLimit) as the real defence against modified
// clients. The host can only judge rate by arrival time, and after a
// network stall the reliable channel delivers the whole backlog at once;
// the host's extra burst absorbs that so honest players never lose lines
// to a hiccup they didn't cause.

#include <algorithm>
#include <chrono>

#include "platform/clock.hpp"

namespace p2p::client {

struct ChatLimit {
    double lines_per_second = 5.0;
    double burst = 10.0;
};

/// What a client allows itself.
inline constexpr ChatLimit kClientChatLimit{.lines_per_second = 5.0, .burst = 10.0};
/// What the host accepts: same rate, room for a stall's backlog.
inline constexpr ChatLimit kHostChatLimit{.lines_per_second = 5.0, .burst = 20.0};

class ChatBudget {
  public:
    ChatBudget(ChatLimit limit, platform::TimePoint now) noexcept
        : limit_{limit}, tokens_{limit.burst}, updated_{now} {}

    /// Spends one line if the budget allows it.
    bool try_spend(platform::TimePoint now) noexcept {
        const double elapsed = std::chrono::duration<double>(now - updated_).count();
        tokens_ =
            std::min(limit_.burst, tokens_ + std::max(0.0, elapsed) * limit_.lines_per_second);
        updated_ = now;
        if (tokens_ < 1.0) {
            return false;
        }
        tokens_ -= 1.0;
        return true;
    }

  private:
    ChatLimit limit_;
    double tokens_;
    platform::TimePoint updated_;
};

}  // namespace p2p::client

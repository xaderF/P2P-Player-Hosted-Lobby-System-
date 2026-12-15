#pragma once

// Token bucket per source IP. Each request spends one token; tokens refill
// at a steady rate up to a burst cap. Requests over the limit are dropped
// silently: replying would hand an attacker a reflection tool.

#include <cstddef>
#include <cstdint>
#include <unordered_map>

#include "platform/clock.hpp"

namespace p2p::matchmaker {

struct RateLimiterConfig {
    double tokens_per_second = 10.0;
    double burst = 20.0;
};

class RateLimiter {
  public:
    explicit RateLimiter(RateLimiterConfig config = {}) : config_{config} {}

    /// Spends a token for `ip` if one is available.
    bool allow(std::uint32_t ip, platform::TimePoint now);

    /// Forgets IPs whose buckets have refilled completely (they behave
    /// exactly like new IPs), so memory tracks only recent senders.
    void prune(platform::TimePoint now);

    [[nodiscard]] std::size_t tracked() const noexcept { return buckets_.size(); }

  private:
    struct Bucket {
        double tokens = 0;
        platform::TimePoint updated{};
    };

    void refill(Bucket& bucket, platform::TimePoint now) const;

    RateLimiterConfig config_;
    std::unordered_map<std::uint32_t, Bucket> buckets_;
};

}  // namespace p2p::matchmaker

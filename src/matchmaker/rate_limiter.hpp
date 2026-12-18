#pragma once

// Token bucket per source IP. Each request spends one token; tokens refill
// at a steady rate up to a burst cap. Requests over the limit are dropped
// silently: replying would hand an attacker a reflection tool.

#include <cstddef>
#include <cstdint>
#include <optional>
#include <unordered_map>

#include "platform/clock.hpp"

namespace p2p::matchmaker {

struct RateLimiterConfig {
    double tokens_per_second = 10.0;
    double burst = 20.0;
    /// Most source IPs tracked at once (~40 bytes each). A flood from
    /// spoofed addresses would otherwise grow the map without limit
    /// between sweeps. When full, IPs we don't track are served without
    /// being tracked (fail open). Refusing them instead would let anyone
    /// lock out every honest player: a player within their rate refills
    /// to a full bucket and is pruned within ~100 ms, so to the limiter
    /// they look new. Per-IP limits can't stop one-packet-per-address
    /// spoofing anyway; what they do stop, one address sending too fast,
    /// still works, since that address's bucket is never full and so is
    /// never pruned.
    std::size_t max_tracked = 65'536;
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
    /// Requests served untracked because the table was full.
    [[nodiscard]] std::uint64_t untracked() const noexcept { return untracked_; }

  private:
    struct Bucket {
        double tokens = 0;
        platform::TimePoint updated{};
    };

    void refill(Bucket& bucket, platform::TimePoint now) const;

    RateLimiterConfig config_;
    std::unordered_map<std::uint32_t, Bucket> buckets_;
    std::optional<platform::TimePoint> last_full_prune_;
    std::uint64_t untracked_ = 0;
};

}  // namespace p2p::matchmaker

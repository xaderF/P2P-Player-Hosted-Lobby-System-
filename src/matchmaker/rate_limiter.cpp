#include "matchmaker/rate_limiter.hpp"

#include <algorithm>
#include <chrono>

namespace p2p::matchmaker {

void RateLimiter::refill(Bucket& bucket, platform::TimePoint now) const {
    const std::chrono::duration<double> elapsed = now - bucket.updated;
    bucket.tokens =
        std::min(config_.burst, bucket.tokens + elapsed.count() * config_.tokens_per_second);
    bucket.updated = now;
}

bool RateLimiter::allow(std::uint32_t ip, platform::TimePoint now) {
    if (buckets_.size() >= config_.max_tracked && !buckets_.contains(ip)) {
        // Full. Pruning is O(n), so at most every 100 ms: pruning on every
        // packet of a flood would trade a memory problem for a CPU one.
        constexpr auto kPruneGap = std::chrono::milliseconds{100};
        if (!last_full_prune_ || now - *last_full_prune_ >= kPruneGap) {
            last_full_prune_ = now;
            prune(now);
        }
        if (buckets_.size() >= config_.max_tracked) {
            ++untracked_;
            return true;  // fail open: see RateLimiterConfig::max_tracked
        }
    }
    auto [it, inserted] = buckets_.try_emplace(ip, Bucket{config_.burst, now});
    Bucket& bucket = it->second;
    if (!inserted) {
        refill(bucket, now);
    }
    if (bucket.tokens < 1.0) {
        return false;
    }
    bucket.tokens -= 1.0;
    return true;
}

void RateLimiter::prune(platform::TimePoint now) {
    std::erase_if(buckets_, [&](auto& entry) {
        refill(entry.second, now);
        return entry.second.tokens >= config_.burst;
    });
}

}  // namespace p2p::matchmaker

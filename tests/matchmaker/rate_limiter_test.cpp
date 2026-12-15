#include "matchmaker/rate_limiter.hpp"

#include <gtest/gtest.h>

namespace p2p::matchmaker {
namespace {

using namespace std::chrono_literals;
using platform::TimePoint;

TEST(RateLimiter, AllowsABurstThenLimits) {
    RateLimiter limiter{{.tokens_per_second = 10, .burst = 5}};
    const TimePoint t{};
    for (int i = 0; i < 5; ++i) {
        EXPECT_TRUE(limiter.allow(1, t)) << i;
    }
    EXPECT_FALSE(limiter.allow(1, t));
}

TEST(RateLimiter, RefillsOverTime) {
    RateLimiter limiter{{.tokens_per_second = 10, .burst = 5}};
    TimePoint t{};
    for (int i = 0; i < 5; ++i) {
        limiter.allow(1, t);
    }
    EXPECT_FALSE(limiter.allow(1, t));
    t += 100ms;  // one token back
    EXPECT_TRUE(limiter.allow(1, t));
    EXPECT_FALSE(limiter.allow(1, t));
}

TEST(RateLimiter, IpsAreIndependent) {
    RateLimiter limiter{{.tokens_per_second = 1, .burst = 1}};
    EXPECT_TRUE(limiter.allow(1, TimePoint{}));
    EXPECT_FALSE(limiter.allow(1, TimePoint{}));
    EXPECT_TRUE(limiter.allow(2, TimePoint{}));
}

TEST(RateLimiter, SustainedRateIsCapped) {
    RateLimiter limiter{{.tokens_per_second = 10, .burst = 20}};
    int allowed = 0;
    TimePoint t{};
    for (int i = 0; i < 1000; ++i) {  // 100 requests/s for 10 s
        allowed += limiter.allow(7, t) ? 1 : 0;
        t += 10ms;
    }
    EXPECT_NEAR(allowed, 20 + 100, 2);  // burst + 10/s × 10 s
}

TEST(RateLimiter, PruneForgetsIdleIps) {
    RateLimiter limiter{{.tokens_per_second = 10, .burst = 5}};
    limiter.allow(1, TimePoint{});
    limiter.allow(2, TimePoint{1s});
    EXPECT_EQ(limiter.tracked(), 2U);
    limiter.prune(TimePoint{1s});
    EXPECT_EQ(limiter.tracked(), 1U) << "ip 1 has refilled; ip 2 is still spent";
}

}  // namespace
}  // namespace p2p::matchmaker

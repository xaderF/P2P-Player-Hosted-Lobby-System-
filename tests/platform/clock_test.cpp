#include "platform/clock.hpp"

#include <gtest/gtest.h>

namespace p2p::platform {
namespace {

using namespace std::chrono_literals;

TEST(FakeClock, OnlyMovesWhenTold) {
    FakeClock clock;
    const auto start = clock.now();
    EXPECT_EQ(clock.now(), start);

    clock.advance(250ms);
    EXPECT_EQ(clock.now() - start, Duration{250ms});

    clock.set(TimePoint{5s});
    EXPECT_EQ(clock.now(), TimePoint{5s});
}

TEST(FakeClock, UsableThroughClockInterface) {
    FakeClock fake{TimePoint{1s}};
    const Clock& clock = fake;
    EXPECT_EQ(clock.now(), TimePoint{1s});
}

TEST(SteadyClock, IsMonotonic) {
    const SteadyClock clock;
    auto previous = clock.now();
    for (int i = 0; i < 1000; ++i) {
        const auto now = clock.now();
        EXPECT_GE(now, previous);
        previous = now;
    }
}

}  // namespace
}  // namespace p2p::platform

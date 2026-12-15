#include "transport/rtt.hpp"

#include <gtest/gtest.h>

namespace p2p::transport {
namespace {

using namespace std::chrono_literals;

TEST(RttEstimator, StartsAtInitialGuess) {
    const RttEstimator rtt{250ms};
    EXPECT_FALSE(rtt.has_samples());
    EXPECT_EQ(rtt.smoothed(), platform::Duration{250ms});
}

TEST(RttEstimator, FirstSampleReplacesGuess) {
    RttEstimator rtt{250ms};
    rtt.add_sample(40ms);
    EXPECT_TRUE(rtt.has_samples());
    EXPECT_EQ(rtt.smoothed(), platform::Duration{40ms});
}

TEST(RttEstimator, LaterSamplesAreBlended) {
    RttEstimator rtt;
    rtt.add_sample(80ms);
    rtt.add_sample(160ms);
    // 7/8 * 80 + 1/8 * 160 = 90
    EXPECT_EQ(rtt.smoothed(), platform::Duration{90ms});
}

TEST(RttEstimator, ConvergesToSteadyValue) {
    RttEstimator rtt;
    rtt.add_sample(500ms);
    for (int i = 0; i < 100; ++i) {
        rtt.add_sample(50ms);
    }
    EXPECT_NEAR(static_cast<double>(rtt.smoothed().count()), 50'000.0, 100.0);
}

TEST(RttEstimator, SingleSpikeHasLimitedEffect) {
    RttEstimator rtt;
    rtt.add_sample(50ms);
    rtt.add_sample(850ms);
    EXPECT_EQ(rtt.smoothed(), platform::Duration{150ms});
}

}  // namespace
}  // namespace p2p::transport

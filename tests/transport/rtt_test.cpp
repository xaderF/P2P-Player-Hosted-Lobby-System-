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

TEST(RttEstimator, InitialTimeoutAllowsForTheGuessBeingWrong) {
    const RttEstimator rtt{100ms};
    EXPECT_EQ(rtt.deviation(), platform::Duration{50ms});
    EXPECT_EQ(rtt.timeout(), platform::Duration{300ms});  // 100 + 4 × 50
}

TEST(RttEstimator, FirstSampleSetsDeviationToHalfOfIt) {
    RttEstimator rtt;
    rtt.add_sample(80ms);
    EXPECT_EQ(rtt.deviation(), platform::Duration{40ms});
    EXPECT_EQ(rtt.timeout(), platform::Duration{240ms});
}

TEST(RttEstimator, DeviationUsesTheMeanBeforeTheSample) {
    RttEstimator rtt;
    rtt.add_sample(80ms);   // mean 80, deviation 40
    rtt.add_sample(160ms);  // error |80 - 160| = 80
    // 3/4 × 40 + 1/4 × 80 = 50
    EXPECT_EQ(rtt.deviation(), platform::Duration{50ms});
    EXPECT_EQ(rtt.smoothed(), platform::Duration{90ms});
}

TEST(RttEstimator, SteadyLinkShrinksTheTimeoutTowardsTheMean) {
    RttEstimator rtt;
    for (int i = 0; i < 100; ++i) {
        rtt.add_sample(50ms);
    }
    EXPECT_LT(rtt.deviation(), platform::Duration{1ms});
    EXPECT_LT(rtt.timeout(), platform::Duration{52ms});
}

TEST(RttEstimator, JitteryLinkWidensTheTimeout) {
    // Alternating 20 and 180 ms: the mean is ~100 ms, but packets often
    // take 180. A timeout of 1.5 × mean (150 ms) would fire on every slow
    // packet; mean + 4 × deviation stays above the slow ones.
    RttEstimator rtt;
    for (int i = 0; i < 100; ++i) {
        rtt.add_sample(i % 2 == 0 ? 20ms : 180ms);
    }
    EXPECT_NEAR(static_cast<double>(rtt.smoothed().count()), 100'000.0, 15'000.0);
    EXPECT_GT(rtt.timeout(), platform::Duration{180ms});
}

}  // namespace
}  // namespace p2p::transport

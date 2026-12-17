// The interpolator: draws behind the host on the host's timeline, by a
// delay that adapts to the losses and jitter it sees.

#include "game/interpolator.hpp"

#include <gtest/gtest.h>

#include <algorithm>
#include <vector>

#include "game/world.hpp"

namespace p2p::game {
namespace {

using namespace std::chrono_literals;
using platform::TimePoint;

/// A snapshot of player 1 at x (y fixed), taken on host tick `tick`.
protocol::Snapshot at(std::uint32_t tick, float x) {
    return {.tick = tick, .players = {{.player_id = 1, .x = quantize(x), .y = quantize(100)}}};
}

/// Host tick `tick` happens at this local time (with zero network delay).
TimePoint when(std::uint32_t tick) {
    return TimePoint{} + 10s + std::chrono::microseconds{kTickDuration.count() * tick};
}

TEST(Interpolator, NothingToDrawBeforeTheFirstSnapshot) {
    Interpolator i;
    EXPECT_TRUE(i.sample(when(0)).empty());
}

TEST(Interpolator, DrawsHalfwayBetweenSnapshots) {
    Interpolator i;
    i.add(at(30, 0), when(30));
    i.add(at(33, 30), when(33));
    i.add(at(36, 60), when(36));
    // 150 ms = 9 ticks behind. At host tick 43.5 we draw tick 34.5:
    // halfway between 33 (x=30) and 36 (x=60).
    const auto drawn = i.sample(when(43) + kTickDuration / 2);
    ASSERT_EQ(drawn.size(), 1U);
    EXPECT_NEAR(drawn[0].x, 45.0F, 0.1F);
    EXPECT_NEAR(drawn[0].y, 100.0F, 0.1F);
}

TEST(Interpolator, HoldsTheNewestPositionWhenSnapshotsStop) {
    Interpolator i;
    i.add(at(30, 0), when(30));
    i.add(at(33, 30), when(33));
    const auto drawn = i.sample(when(33) + 2s);
    ASSERT_EQ(drawn.size(), 1U);
    EXPECT_NEAR(drawn[0].x, 30.0F, 0.1F);  // no extrapolation past the newest
}

TEST(Interpolator, IgnoresStaleAndDuplicateSnapshots) {
    Interpolator i;
    i.add(at(33, 30), when(33));
    i.add(at(30, 999), when(34));  // late, older
    i.add(at(33, 999), when(34));  // duplicate tick
    EXPECT_EQ(i.buffered(), 1U);
}

TEST(Interpolator, NeverGoesBackInTime) {
    Interpolator i;
    i.add(at(30, 0), when(30));
    i.add(at(33, 30), when(33));
    i.add(at(36, 60), when(36));
    (void)i.sample(when(40));
    const double before = i.render_tick();
    // A snapshot that arrives very late drags the clock estimate back...
    i.add(at(39, 90), when(39) + 300ms);
    // ...but what's drawn must not jump backwards.
    (void)i.sample(when(40));
    EXPECT_GE(i.render_tick(), before);
}

TEST(Interpolator, JitteryArrivalStillGivesSmoothMovement) {
    // Constant speed on the host; snapshots arrive with ±20 ms of jitter.
    // Each 16 ms frame should move a similar distance: no stutter.
    Interpolator i;
    const float speed_per_tick = kSpeed * kTickSeconds;
    const int jitter_ms[] = {0, 18, -12, 20, 5, -20, 11, -3, 19, -17};
    float last_x = -1.0F;
    float max_step = 0.0F;
    int frames = 0;
    for (std::uint32_t tick = 0; tick <= 300; ++tick) {
        if (tick % kTicksPerSnapshot == 0) {
            const auto delay = 40ms + std::chrono::milliseconds{jitter_ms[(tick / 3) % 10]};
            i.add(at(tick, static_cast<float>(tick) * speed_per_tick), when(tick) + delay);
        }
        if (tick > 60) {  // after warm-up, draw at ~60 fps
            const auto drawn = i.sample(when(tick) + 100ms);
            ASSERT_EQ(drawn.size(), 1U);
            if (last_x >= 0.0F) {
                max_step = std::max(max_step, drawn[0].x - last_x);
                EXPECT_GE(drawn[0].x, last_x) << "moved backwards at tick " << tick;
            }
            last_x = drawn[0].x;
            ++frames;
        }
    }
    EXPECT_GT(frames, 200);
    EXPECT_LT(max_step, 2.5F * speed_per_tick) << "a frame jumped too far: visible stutter";
}

TEST(Interpolator, NewPlayersAppearAtTheirPosition) {
    Interpolator i;
    i.add(at(30, 0), when(30));
    auto two = at(33, 30);
    two.players.push_back({.player_id = 2, .x = quantize(500), .y = quantize(400)});
    i.add(two, when(33));
    const auto drawn = i.sample(when(41) + kTickDuration / 2);  // between 30 and 33
    ASSERT_EQ(drawn.size(), 2U);
    EXPECT_NEAR(drawn[1].x, 500.0F, 0.1F);  // not interpolated in from 0,0
}

/// Feeds a snapshot every 3 ticks from `from` to `to` (skipping any tick in
/// `lost`), sampling every frame; returns the render ticks drawn.
std::vector<double> run(Interpolator& i, std::uint32_t from, std::uint32_t to,
                        const std::vector<std::uint32_t>& lost = {}) {
    std::vector<double> drawn;
    for (std::uint32_t t = from; t < to; ++t) {
        if (t % kTicksPerSnapshot == 0 && std::ranges::find(lost, t) == lost.end()) {
            i.add(at(t, static_cast<float>(t)), when(t));
        }
        static_cast<void>(i.sample(when(t)));
        drawn.push_back(i.render_tick());
    }
    return drawn;
}

double ms(platform::Duration d) {
    return std::chrono::duration<double, std::milli>(d).count();
}

TEST(Interpolator, CleanNetworkShrinksTheDelayToTheMinimum) {
    Interpolator i;
    EXPECT_NEAR(ms(i.delay()), 150.0, 1.0) << "starts at the safe default";
    run(i, 0, 300);  // 5 s, no loss, no jitter
    EXPECT_NEAR(ms(i.target_delay()), ms(kMinInterpolationDelay), 1.0);
    EXPECT_NEAR(ms(i.delay()), ms(kMinInterpolationDelay), 1.0)
        << "less lag once the link proves clean";
}

TEST(Interpolator, LossGrowsTheDelayWithoutJumpsOrReversals) {
    Interpolator i;
    run(i, 0, 300);
    // Two snapshots in a row lost: a 9-tick gap.
    const auto drawn = run(i, 300, 420, {303, 306});
    EXPECT_GT(ms(i.target_delay()), 150.0) << "gap 9 + margin 1 = 10 ticks ≈ 167 ms";
    EXPECT_GT(ms(i.delay()), 150.0);
    for (std::size_t k = 1; k < drawn.size(); ++k) {
        const double step = drawn[k] - drawn[k - 1];
        EXPECT_GE(step, 0.0) << "never backwards";
        EXPECT_LE(step, 1.06) << "never faster than the 5% speed-up";
    }
}

TEST(Interpolator, DelayRelaxesOnceTheNetworkRecovers) {
    Interpolator i;
    run(i, 0, 300);
    run(i, 300, 330, {303, 306, 309});
    const auto grown = i.delay();
    run(i, 330, 700);  // ~6 s clean: the streak leaves the window
    EXPECT_LT(i.delay(), grown);
    EXPECT_NEAR(ms(i.delay()), ms(kMinInterpolationDelay), 1.0);
}

TEST(Interpolator, DelayIsCapped) {
    Interpolator i;
    // Snapshots 30 ticks (0.5 s) apart: far beyond what the cap allows.
    for (std::uint32_t t = 0; t < 600; ++t) {
        if (t % 30 == 0) {
            i.add(at(t, 0), when(t));
        }
        static_cast<void>(i.sample(when(t)));
    }
    EXPECT_NEAR(ms(i.target_delay()), ms(kMaxInterpolationDelay), 1.0);
    EXPECT_LE(i.delay(), platform::Duration{kMaxInterpolationDelay} + 1ms);
}

}  // namespace
}  // namespace p2p::game

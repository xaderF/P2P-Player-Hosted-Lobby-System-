// The interpolator: draws 100 ms behind the host, on the host's timeline.

#include "game/interpolator.hpp"

#include <gtest/gtest.h>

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

}  // namespace
}  // namespace p2p::game

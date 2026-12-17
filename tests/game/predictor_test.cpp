// Client-side prediction of our own square (game/predictor.hpp).

#include "game/predictor.hpp"

#include <gtest/gtest.h>

#include "game/world.hpp"
#include "protocol/messages.hpp"

namespace p2p::game {
namespace {

using namespace std::chrono_literals;
namespace button = protocol::button;
using platform::TimePoint;

constexpr platform::Duration kSettle = 300ms;

class PredictorTest : public ::testing::Test {
  protected:
    PredictorTest() { p.on_authoritative(100.0F, 100.0F, now, kSettle); }

    /// Holds `buttons` for `d`, advancing at 60 fps like a window would.
    void hold(std::uint8_t buttons, platform::Duration d) {
        const auto until = now + d;
        while (now < until) {
            p.advance(buttons, true, now);
            now += 16ms;
        }
        p.advance(buttons, true, now);
    }

    TimePoint now{};
    Predictor p;
};

TEST_F(PredictorTest, StartsAtTheFirstAuthoritativePosition) {
    EXPECT_TRUE(p.active());
    EXPECT_FLOAT_EQ(p.x(), 100.0F);
    EXPECT_FLOAT_EQ(p.y(), 100.0F);
    EXPECT_FALSE(Predictor{}.active());
}

TEST_F(PredictorTest, MovesOnTheNextFrameLikeTheHostWould) {
    p.advance(button::kRight, true, now);
    now += 17ms;
    p.advance(button::kRight, true, now);
    EXPECT_GT(p.x(), 100.0F) << "no round trip before we see ourselves move";

    // Over a second, exactly the host's step(): 60 ticks at kSpeed.
    Predictor q;
    TimePoint t{};
    q.on_authoritative(100.0F, 100.0F, t, kSettle);
    for (int frame = 0; frame < 50; ++frame) {
        q.advance(button::kRight, true, t);
        t += 20ms;
    }
    q.advance(0, true, t - 1us);  // 60 ticks: at 0, 16.67, ..., 983.3 ms
    EXPECT_NEAR(q.predicted()->x, 100.0F + kSpeed, 0.01F);
}

TEST_F(PredictorTest, StaysPutWhileTheGameIsNotRunning) {
    p.advance(button::kRight, false, now);
    now += 500ms;
    p.advance(button::kRight, false, now);
    EXPECT_FLOAT_EQ(p.x(), 100.0F);
}

TEST_F(PredictorTest, TrailingSnapshotsWhileMovingAreNotCorrections) {
    hold(button::kRight, 1s);
    // The host's view trails by ~a round trip of movement.
    p.on_authoritative(p.predicted()->x - (kSpeed * 0.25F), 100.0F, now, kSettle);
    EXPECT_EQ(p.corrections(), 0U);
    EXPECT_EQ(p.snaps(), 0U);
}

TEST_F(PredictorTest, AtRestDriftSlidesOverToTheHost) {
    hold(button::kRight, 500ms);
    hold(0, 400ms);  // settled: no change for longer than kSettle
    const float before = p.x();
    const float host_x = before + 6.0F;  // a release that reached the host a little late
    p.on_authoritative(host_x, 100.0F, now, kSettle);
    EXPECT_EQ(p.corrections(), 1U);
    EXPECT_FLOAT_EQ(p.predicted()->x, host_x);
    EXPECT_FLOAT_EQ(p.x(), before) << "no jump on the frame the correction arrives";
    hold(0, 50ms);
    EXPECT_GT(p.x(), before);
    EXPECT_LT(p.x(), host_x);
    hold(0, 250ms);
    EXPECT_NEAR(p.x(), host_x, 0.5F) << "most of the way within ~0.3 s";
    hold(0, 300ms);
    EXPECT_NEAR(p.x(), host_x, 0.01F);
}

TEST_F(PredictorTest, NoCorrectionBeforeTheHostHasCaughtUp) {
    hold(button::kRight, 500ms);
    hold(0, 100ms);  // released, but the host may still be moving us
    p.on_authoritative(p.predicted()->x - 20.0F, 100.0F, now, kSettle);
    EXPECT_EQ(p.corrections(), 0U);
}

TEST_F(PredictorTest, ARespawnSnapsImmediately) {
    hold(button::kRight, 1s);
    p.on_authoritative(48.0F, 48.0F, now, kSettle);  // /reset: back to the corner
    hold(0, 400ms);
    p.on_authoritative(500.0F, 48.0F, now, kSettle);  // and a big disagreement at rest
    EXPECT_EQ(p.snaps(), 2U);
    EXPECT_FLOAT_EQ(p.x(), 500.0F);
}

TEST_F(PredictorTest, DrawnSmoothlyBetweenTicks) {
    // 62.5 fps against 60 Hz ticks: some frames hold no tick boundary.
    // The square must still move on every frame, by about the same amount.
    p.advance(button::kRight, true, now);
    float last = p.x();
    for (int i = 0; i < 100; ++i) {
        now += 16ms;
        p.advance(button::kRight, true, now);
        EXPECT_NEAR(p.x() - last, kSpeed * 0.016F, 0.05F) << "frame " << i;
        last = p.x();
    }
}

TEST_F(PredictorTest, WallsStopUsAsTheyStopTheHost) {
    hold(button::kLeft | button::kUp, 3s);
    EXPECT_FLOAT_EQ(p.x(), 0.0F);
    EXPECT_FLOAT_EQ(p.y(), 0.0F);
}

}  // namespace
}  // namespace p2p::game

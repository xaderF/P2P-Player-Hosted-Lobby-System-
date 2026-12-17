#include "game/predictor.hpp"

#include <algorithm>
#include <chrono>
#include <cmath>

#include "game/world.hpp"

namespace p2p::game {

void Predictor::advance(std::uint8_t buttons, bool moving, platform::TimePoint now) {
    const auto effective = static_cast<std::uint8_t>(moving ? buttons : 0);
    if (!state_) {
        buttons_ = effective;
        moving_ = moving;
        return;
    }
    if (!next_tick_) {
        next_tick_ = now;
    }
    // Catch up in host-sized ticks with the buttons held until now. After
    // a long stall, skip ahead like the host does rather than fast-forward.
    constexpr int kMaxCatchUp = 30;
    int steps = 0;
    while (now >= *next_tick_ && steps < kMaxCatchUp) {
        WorldState one{.tick = 0, .players = {*state_}};
        one.players[0].buttons = buttons_;
        state_ = step(one, kTickSeconds).players[0];
        offset_x_ *= kSmoothing;
        offset_y_ *= kSmoothing;
        if (std::hypot(offset_x_, offset_y_) < kAgree / 2) {
            offset_x_ = offset_y_ = 0.0F;  // a geometric slide never quite ends
        }
        *next_tick_ += kTickDuration;
        ++steps;
    }
    if (now >= *next_tick_) {
        next_tick_ = now + kTickDuration;
    }
    if (effective != buttons_ || moving != moving_) {
        last_change_ = now;
    }
    buttons_ = effective;
    moving_ = moving;

    // Draw partway into the tick in progress: frames don't line up with
    // 60 Hz ticks, and without this a frame that holds no tick boundary
    // (one in ~25 at 62.5 fps) shows the square standing still.
    const auto into_tick = kTickDuration - (*next_tick_ - now);
    const float fraction = std::chrono::duration<float>(into_tick).count() /
                           std::chrono::duration<float>(kTickDuration).count();
    WorldState one{.tick = 0, .players = {*state_}};
    one.players[0].buttons = buttons_;
    const auto ahead = step(one, kTickSeconds * std::clamp(fraction, 0.0F, 1.0F)).players[0];
    ahead_x_ = ahead.x - state_->x;
    ahead_y_ = ahead.y - state_->y;
}

void Predictor::on_authoritative(float x, float y, platform::TimePoint now,
                                 platform::Duration settle) {
    if (!state_) {
        state_ = PlayerState{.id = 0, .x = x, .y = y, .buttons = 0};
        next_tick_.reset();
        last_change_ = now;
        return;
    }
    const float ex = x - state_->x;
    const float ey = y - state_->y;
    const float error = std::hypot(ex, ey);
    if (error <= kAgree) {
        return;
    }
    const bool settled = buttons_ == 0 && now - last_change_ >= settle;
    // In motion, the snapshot trails us by up to `settle` of movement;
    // only an error beyond that is a real disagreement.
    const float allowed =
        settled ? kSnapDistance
                : kSnapDistance + (kSpeed * std::chrono::duration<float>(settle).count());
    if (error > allowed) {
        // Not drift: a respawn, or the host overruled us. Show the truth now.
        state_->x = x;
        state_->y = y;
        offset_x_ = 0.0F;
        offset_y_ = 0.0F;
        ahead_x_ = 0.0F;
        ahead_y_ = 0.0F;
        ++snaps_;
        return;
    }
    if (!settled) {
        return;  // in motion, or the host hasn't caught up with us yet
    }
    // Both at rest: adopt the host's position, but keep drawing where we
    // were and let the offset slide out over the next few ticks.
    state_->x = x;
    state_->y = y;
    offset_x_ -= ex;
    offset_y_ -= ey;
    ++corrections_;
}

float Predictor::x() const noexcept {
    return state_ ? state_->x + ahead_x_ + offset_x_ : 0.0F;
}

float Predictor::y() const noexcept {
    return state_ ? state_->y + ahead_y_ + offset_y_ : 0.0F;
}

const PlayerState* Predictor::predicted() const noexcept {
    return state_ ? &*state_ : nullptr;
}

void Predictor::clear() noexcept {
    *this = Predictor{};
}

}  // namespace p2p::game

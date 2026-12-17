#pragma once

// Client-side prediction of our own square (PLANNING.md §2.1).
//
// Without it a key press shows up a full round trip plus the interpolation
// delay later (~200-400 ms on a typical link): the host has to see the
// input, move us, and snapshot it back, and then the interpolator draws
// that snapshot late on purpose. With it, our square moves on the very
// next frame, because we run the same step() as the host on our own copy.
//
// Reconciling with the host: movement here can't be disputed (no
// collisions, the same deterministic step and walls), so the only drift
// is timing. A press or release reaches the host a few ms early or late
// and the host runs it for a tick more or less. That error can only be
// measured once both copies are at rest: while moving, the host's
// snapshot is always "behind" by however long it took to arrive. So:
//
//   * at rest, and settled (no key change for longer than an input takes
//     to reach the host and its snapshot to come back), adopt the host's
//     position, sliding the drawn square over to it in ~100 ms instead
//     of jumping;
//   * any time, an error too large to be timing (a respawn at /start or
//     /reset, or a host that ignored us) snaps to the host at once. In
//     motion, "too large" adds the distance covered in `settle`, the most
//     a snapshot can trail us by;
//   * otherwise, trust the prediction.

#include <cstdint>
#include <optional>

#include "game/simulation.hpp"
#include "platform/clock.hpp"

namespace p2p::game {

class Predictor {
  public:
    /// An error beyond this can't be timing drift (at kSpeed it would take
    /// ~200 ms of disagreement): snap instead of sliding.
    static constexpr float kSnapDistance = 48.0F;
    /// Below this (well under a pixel) the host and we agree.
    static constexpr float kAgree = 0.1F;
    /// Per tick, the drawn offset keeps this much of itself: ~100 ms to
    /// close 90% of a correction at 60 Hz.
    static constexpr float kSmoothing = 0.85F;

    /// Whether we have a position yet (from the first snapshot with us in it).
    [[nodiscard]] bool active() const noexcept { return state_.has_value(); }

    /// Runs our square forward to `now` with `buttons` held, in the same
    /// fixed ticks as the host. Call before the buttons change, and before
    /// drawing. `moving` false (the game isn't running) holds it still.
    void advance(std::uint8_t buttons, bool moving, platform::TimePoint now);

    /// Our position in a snapshot that arrived at `now`. `settle` is how
    /// long after a key change the host's copy is surely at rest too:
    /// round trip + snapshot interval + margin.
    void on_authoritative(float x, float y, platform::TimePoint now, platform::Duration settle);

    /// Where to draw our square: the prediction plus a correction still
    /// sliding out.
    [[nodiscard]] float x() const noexcept;
    [[nodiscard]] float y() const noexcept;
    /// The true predicted position (no smoothing), for tests.
    [[nodiscard]] const PlayerState* predicted() const noexcept;

    /// Corrections applied (smoothly) and snaps, for tests and the overlay.
    [[nodiscard]] std::uint32_t corrections() const noexcept { return corrections_; }
    [[nodiscard]] std::uint32_t snaps() const noexcept { return snaps_; }

    void clear() noexcept;

  private:
    std::optional<PlayerState> state_;
    float offset_x_ = 0.0F;  ///< Correction still sliding out.
    float offset_y_ = 0.0F;
    float ahead_x_ = 0.0F;  ///< How far into the current tick we've drawn.
    float ahead_y_ = 0.0F;
    std::optional<platform::TimePoint> next_tick_;
    platform::TimePoint last_change_{};
    std::uint8_t buttons_ = 0;
    bool moving_ = false;
    std::uint32_t corrections_ = 0;
    std::uint32_t snaps_ = 0;
};

}  // namespace p2p::game

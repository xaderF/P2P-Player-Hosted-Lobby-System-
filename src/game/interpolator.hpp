#pragma once

// Smooths 20 Hz snapshots into 60+ fps movement (PLANNING.md §2.5).
//
// The client draws the room some delay behind the host, blending the two
// snapshots around that moment. The delay adapts: it has to cover the
// longest gap between received snapshots (losses) plus how late they
// arrive (jitter), and nothing more, since every tick of delay is a tick
// of lag the player sees. It starts at kInterpolationDelay and slews
// towards that need: up quickly (playback briefly slows), down gently
// (playback speeds up by a few percent), never by jumping. Time is measured in host ticks, not
// arrival times: each snapshot carries the tick it was taken on, so network
// jitter changes when a snapshot arrives but not where it sits on the
// timeline. The client estimates "the host's tick now" from a smoothed
// offset between its own clock and the ticks it has seen.

#include <cstdint>
#include <deque>
#include <optional>
#include <vector>

#include "platform/clock.hpp"
#include "protocol/messages.hpp"

namespace p2p::game {

struct DrawnPlayer {
    std::uint8_t id = 0;
    float x = 0.0F;
    float y = 0.0F;
};

class Interpolator {
  public:
    Interpolator() noexcept;

    /// Snapshots older than the newest one already held are ignored.
    void add(const protocol::Snapshot& snapshot, platform::TimePoint received_at);

    /// Where every player should be drawn at `now`. Empty before the first
    /// snapshot. Holds the newest positions if snapshots stop arriving
    /// (never extrapolates: a guess that's wrong looks worse than a pause).
    [[nodiscard]] std::vector<DrawnPlayer> sample(platform::TimePoint now);

    /// The host tick being drawn at the last sample() (for tests, overlays).
    [[nodiscard]] double render_tick() const noexcept { return render_tick_; }
    /// The current interpolation delay, and the one it is moving towards.
    [[nodiscard]] platform::Duration delay() const noexcept;
    [[nodiscard]] platform::Duration target_delay() const noexcept;
    [[nodiscard]] std::size_t buffered() const noexcept { return buffer_.size(); }
    void clear();

  private:
    [[nodiscard]] static double ticks_at(platform::TimePoint t) noexcept;

    void update_target() noexcept;

    std::deque<protocol::Snapshot> buffer_;  ///< Oldest first.
    /// Smoothed (host tick − local time in ticks).
    std::optional<double> offset_;
    double render_tick_ = 0.0;

    /// Recent arrivals: the tick gap since the previous snapshot, and how
    /// many ticks later than the best-case offset it came.
    struct Arrival {
        double gap = 0.0;
        double lateness = 0.0;
    };
    std::deque<Arrival> recent_;
    double delay_ticks_;  ///< Current delay, in host ticks. NOLINT(*-use-default-member-init): its
                          ///< constant lives in the .cpp
    double
        target_delay_ticks_;  ///< Where delay_ticks_ is heading. NOLINT(*-use-default-member-init)
    std::optional<double> last_sample_ticks_;
};

}  // namespace p2p::game

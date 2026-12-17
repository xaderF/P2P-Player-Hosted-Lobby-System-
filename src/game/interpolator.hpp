#pragma once

// Smooths 20 Hz snapshots into 60+ fps movement (PLANNING.md §2.5).
//
// The client draws the room kInterpolationDelay behind the host, blending
// the two snapshots around that moment. Time is measured in host ticks, not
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
    /// Snapshots older than the newest one already held are ignored.
    void add(const protocol::Snapshot& snapshot, platform::TimePoint received_at);

    /// Where every player should be drawn at `now`. Empty before the first
    /// snapshot. Holds the newest positions if snapshots stop arriving
    /// (never extrapolates: a guess that's wrong looks worse than a pause).
    [[nodiscard]] std::vector<DrawnPlayer> sample(platform::TimePoint now);

    /// The host tick being drawn at the last sample() (for tests, overlays).
    [[nodiscard]] double render_tick() const noexcept { return render_tick_; }
    [[nodiscard]] std::size_t buffered() const noexcept { return buffer_.size(); }
    void clear();

  private:
    [[nodiscard]] static double ticks_at(platform::TimePoint t) noexcept;

    std::deque<protocol::Snapshot> buffer_;  ///< Oldest first.
    /// Smoothed (host tick − local time in ticks).
    std::optional<double> offset_;
    double render_tick_ = 0.0;
};

}  // namespace p2p::game

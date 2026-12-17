#include "game/interpolator.hpp"

#include <algorithm>
#include <chrono>

#include "game/world.hpp"

namespace p2p::game {

namespace {

/// Snapshots kept: ~0.5 s at 20 Hz, more than the most we ever draw behind.
constexpr std::size_t kMaxBuffered = 10;
/// How quickly the clock offset follows new snapshots. Small: one late
/// packet shouldn't jerk the timeline; a real drift still gets absorbed.
constexpr double kOffsetSmoothing = 0.1;

constexpr double to_ticks(std::chrono::milliseconds d) noexcept {
    return std::chrono::duration<double>(d).count() * static_cast<double>(kTickRate);
}

constexpr double kInitialDelayTicks = to_ticks(kInterpolationDelay);
constexpr double kMinDelayTicks = to_ticks(kMinInterpolationDelay);
constexpr double kMaxDelayTicks = to_ticks(kMaxInterpolationDelay);
/// Arrivals remembered for the target: ~2 s at 20 Hz. Long enough to have
/// seen this link's typical worst loss streak, short enough to relax soon
/// after the network recovers.
constexpr std::size_t kRecentArrivals = 40;
/// Headroom on top of the worst gap + lateness seen.
constexpr double kMarginTicks = 1.0;
/// How fast the delay follows its target, in ticks of delay per tick of
/// real time: growing slows playback to 75% for a moment; shrinking
/// speeds it up by 5%, which nobody notices.
constexpr double kSlewUp = 0.25;
constexpr double kSlewDown = 0.05;

}  // namespace

Interpolator::Interpolator() noexcept
    : delay_ticks_{kInitialDelayTicks}, target_delay_ticks_{kInitialDelayTicks} {}

platform::Duration Interpolator::delay() const noexcept {
    return std::chrono::duration_cast<platform::Duration>(
        std::chrono::duration<double>(delay_ticks_ / static_cast<double>(kTickRate)));
}

platform::Duration Interpolator::target_delay() const noexcept {
    return std::chrono::duration_cast<platform::Duration>(
        std::chrono::duration<double>(target_delay_ticks_ / static_cast<double>(kTickRate)));
}

void Interpolator::update_target() noexcept {
    double gap = 0.0;
    double lateness = 0.0;
    for (const auto& a : recent_) {
        gap = std::max(gap, a.gap);
        lateness = std::max(lateness, a.lateness);
    }
    target_delay_ticks_ = std::clamp(gap + lateness + kMarginTicks, kMinDelayTicks, kMaxDelayTicks);
}

double Interpolator::ticks_at(platform::TimePoint t) noexcept {
    return std::chrono::duration<double>(t.time_since_epoch()).count() *
           static_cast<double>(kTickRate);
}

void Interpolator::add(const protocol::Snapshot& snapshot, platform::TimePoint received_at) {
    if (!buffer_.empty() && snapshot.tick <= buffer_.back().tick) {
        return;  // stale or duplicate
    }
    const double gap = buffer_.empty() ? static_cast<double>(kTicksPerSnapshot)
                                       : static_cast<double>(snapshot.tick - buffer_.back().tick);
    buffer_.push_back(snapshot);
    while (buffer_.size() > kMaxBuffered) {
        buffer_.pop_front();
    }

    const double sample = static_cast<double>(snapshot.tick) - ticks_at(received_at);
    // Take the first sample as is. After that, smooth; but if a snapshot
    // arrives "early" (less delay than we assumed), jump towards it, since
    // the minimum one-way delay is the best estimate of the true offset.
    if (!offset_ || sample > *offset_) {
        offset_ = sample;
    } else {
        *offset_ += (sample - *offset_) * kOffsetSmoothing;
    }

    recent_.push_back(Arrival{.gap = gap, .lateness = std::max(0.0, *offset_ - sample)});
    while (recent_.size() > kRecentArrivals) {
        recent_.pop_front();
    }
    update_target();
}

std::vector<DrawnPlayer> Interpolator::sample(platform::TimePoint now) {
    std::vector<DrawnPlayer> out;
    if (buffer_.empty()) {
        return out;
    }
    // Move the delay towards its target, in proportion to elapsed time.
    const double now_ticks = ticks_at(now);
    if (last_sample_ticks_) {
        const double elapsed = std::max(0.0, now_ticks - *last_sample_ticks_);
        if (target_delay_ticks_ > delay_ticks_) {
            delay_ticks_ = std::min(target_delay_ticks_, delay_ticks_ + (elapsed * kSlewUp));
        } else {
            delay_ticks_ = std::max(target_delay_ticks_, delay_ticks_ - (elapsed * kSlewDown));
        }
    }
    last_sample_ticks_ = now_ticks;

    // Never go backwards in time, even if the offset estimate moves back.
    render_tick_ = std::max(render_tick_, now_ticks + *offset_ - delay_ticks_);

    // The two snapshots around render_tick_; hold at either end.
    const auto after = std::ranges::find_if(buffer_, [this](const protocol::Snapshot& s) {
        return static_cast<double>(s.tick) > render_tick_;
    });
    const protocol::Snapshot* a = nullptr;
    const protocol::Snapshot* b = nullptr;
    double t = 0.0;
    if (after == buffer_.begin()) {
        a = b = &buffer_.front();
    } else if (after == buffer_.end()) {
        a = b = &buffer_.back();
    } else {
        a = &*std::prev(after);
        b = &*after;
        t = (render_tick_ - static_cast<double>(a->tick)) / static_cast<double>(b->tick - a->tick);
    }

    for (const auto& pb : b->players) {
        const auto pa =
            std::ranges::find(a->players, pb.player_id, &protocol::SnapshotPlayer::player_id);
        const float xb = dequantize(pb.x);
        const float yb = dequantize(pb.y);
        if (pa == a->players.end()) {
            out.push_back({pb.player_id, xb, yb});  // just appeared
            continue;
        }
        const auto lerp = [t](float from, float to) {
            return from + ((to - from) * static_cast<float>(t));
        };
        out.push_back({pb.player_id, lerp(dequantize(pa->x), xb), lerp(dequantize(pa->y), yb)});
    }
    return out;
}

void Interpolator::clear() {
    buffer_.clear();
    offset_.reset();
    render_tick_ = 0.0;
    recent_.clear();
    delay_ticks_ = kInitialDelayTicks;
    target_delay_ticks_ = kInitialDelayTicks;
    last_sample_ticks_.reset();
}

}  // namespace p2p::game

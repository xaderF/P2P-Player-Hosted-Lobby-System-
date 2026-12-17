#include "game/interpolator.hpp"

#include <algorithm>
#include <chrono>

#include "game/world.hpp"

namespace p2p::game {

namespace {

/// Snapshots kept: ~0.5 s at 20 Hz, far more than the 100 ms we draw behind.
constexpr std::size_t kMaxBuffered = 10;
/// How quickly the clock offset follows new snapshots. Small: one late
/// packet shouldn't jerk the timeline; a real drift still gets absorbed.
constexpr double kOffsetSmoothing = 0.1;

constexpr double kDelayTicks =
    std::chrono::duration<double>(kInterpolationDelay).count() * static_cast<double>(kTickRate);

}  // namespace

double Interpolator::ticks_at(platform::TimePoint t) noexcept {
    return std::chrono::duration<double>(t.time_since_epoch()).count() *
           static_cast<double>(kTickRate);
}

void Interpolator::add(const protocol::Snapshot& snapshot, platform::TimePoint received_at) {
    if (!buffer_.empty() && snapshot.tick <= buffer_.back().tick) {
        return;  // stale or duplicate
    }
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
}

std::vector<DrawnPlayer> Interpolator::sample(platform::TimePoint now) {
    std::vector<DrawnPlayer> out;
    if (buffer_.empty()) {
        return out;
    }
    // Never go backwards in time, even if the offset estimate moves back.
    render_tick_ = std::max(render_tick_, ticks_at(now) + *offset_ - kDelayTicks);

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
        t = (render_tick_ - static_cast<double>(a->tick)) /
            static_cast<double>(b->tick - a->tick);
    }

    for (const auto& pb : b->players) {
        const auto pa = std::ranges::find(a->players, pb.player_id,
                                          &protocol::SnapshotPlayer::player_id);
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
}

}  // namespace p2p::game

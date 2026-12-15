#pragma once

// Monotonic time, injectable so tests can control it.
//
// Lower layers (transport) take `TimePoint now` as a parameter rather than
// owning a Clock; only application main loops read a Clock directly.

#include <chrono>

namespace p2p::platform {

using Duration = std::chrono::microseconds;
using TimePoint = std::chrono::time_point<std::chrono::steady_clock, Duration>;

class Clock {
  public:
    Clock() = default;
    virtual ~Clock() = default;
    Clock(const Clock&) = delete;
    Clock& operator=(const Clock&) = delete;
    Clock(Clock&&) = delete;
    Clock& operator=(Clock&&) = delete;

    [[nodiscard]] virtual TimePoint now() const = 0;
};

/// Real monotonic time (std::chrono::steady_clock).
class SteadyClock final : public Clock {
  public:
    [[nodiscard]] TimePoint now() const override;
};

/// Time that only moves when told to.
class FakeClock final : public Clock {
  public:
    explicit FakeClock(TimePoint start = TimePoint{}) noexcept : now_{start} {}

    [[nodiscard]] TimePoint now() const override { return now_; }

    void advance(Duration d) noexcept { now_ += d; }
    void set(TimePoint t) noexcept { now_ = t; }

  private:
    TimePoint now_;
};

}  // namespace p2p::platform

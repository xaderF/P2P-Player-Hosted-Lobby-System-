#pragma once

// Smoothed round-trip-time estimate (exponential moving average).
//
// Each packet has a unique sequence number, even when it is a resend, so an
// ack identifies exactly which transmission arrived. That avoids the
// retransmission ambiguity TCP needs Karn's algorithm for.

#include "platform/clock.hpp"

namespace p2p::transport {

class RttEstimator {
  public:
    /// Weight of each new sample (TCP uses 1/8).
    static constexpr double kAlpha = 0.125;

    explicit RttEstimator(platform::Duration initial = std::chrono::milliseconds{100}) noexcept
        : smoothed_{initial} {}

    void add_sample(platform::Duration sample) noexcept;

    /// The current estimate (the initial guess until the first sample).
    [[nodiscard]] platform::Duration smoothed() const noexcept { return smoothed_; }
    [[nodiscard]] bool has_samples() const noexcept { return has_samples_; }

  private:
    platform::Duration smoothed_;
    bool has_samples_ = false;
};

}  // namespace p2p::transport

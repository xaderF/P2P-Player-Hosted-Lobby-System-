#pragma once

// Round-trip-time estimate: a smoothed mean and a smoothed mean deviation,
// as TCP keeps them (RFC 6298). The deviation is what makes the resend
// timeout safe on jittery links: a fixed multiple of the mean resends too
// early whenever a few packets are late.
//
// Each packet has a unique sequence number, even when it is a resend, so an
// ack identifies exactly which transmission arrived. That avoids the
// retransmission ambiguity TCP needs Karn's algorithm for.

#include "platform/clock.hpp"

namespace p2p::transport {

class RttEstimator {
  public:
    /// Weight of each new sample in the mean (TCP: 1/8).
    static constexpr double kAlpha = 0.125;
    /// Weight of each new sample in the deviation (TCP: 1/4).
    static constexpr double kBeta = 0.25;
    /// How many deviations above the mean the timeout sits (TCP: 4).
    static constexpr int kDeviations = 4;

    explicit RttEstimator(platform::Duration initial = std::chrono::milliseconds{100}) noexcept
        : smoothed_{initial}, deviation_{initial / 2} {}

    void add_sample(platform::Duration sample) noexcept;

    /// The current mean (the initial guess until the first sample).
    [[nodiscard]] platform::Duration smoothed() const noexcept { return smoothed_; }
    /// The current mean deviation (half the initial guess until then).
    [[nodiscard]] platform::Duration deviation() const noexcept { return deviation_; }
    /// How long to wait for an ack before resending: mean + 4 × deviation.
    [[nodiscard]] platform::Duration timeout() const noexcept {
        return smoothed_ + kDeviations * deviation_;
    }
    [[nodiscard]] bool has_samples() const noexcept { return has_samples_; }

  private:
    platform::Duration smoothed_;
    platform::Duration deviation_;
    bool has_samples_ = false;
};

}  // namespace p2p::transport

#include "transport/rtt.hpp"

#include <cmath>

namespace p2p::transport {

namespace {

platform::Duration blend(platform::Duration old, double sample, double weight) noexcept {
    const double mixed = (1.0 - weight) * static_cast<double>(old.count()) + weight * sample;
    return platform::Duration{std::llround(mixed)};
}

}  // namespace

void RttEstimator::add_sample(platform::Duration sample) noexcept {
    if (!has_samples_) {
        smoothed_ = sample;
        deviation_ = sample / 2;
        has_samples_ = true;
        return;
    }
    // Deviation first, against the mean before this sample (RFC 6298 §2.3).
    const auto error = std::abs(static_cast<double>((smoothed_ - sample).count()));
    deviation_ = blend(deviation_, error, kBeta);
    smoothed_ = blend(smoothed_, static_cast<double>(sample.count()), kAlpha);
}

}  // namespace p2p::transport

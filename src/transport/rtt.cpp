#include "transport/rtt.hpp"

#include <cmath>

namespace p2p::transport {

void RttEstimator::add_sample(platform::Duration sample) noexcept {
    if (!has_samples_) {
        smoothed_ = sample;
        has_samples_ = true;
        return;
    }
    const double blended = (1.0 - kAlpha) * static_cast<double>(smoothed_.count()) +
                           kAlpha * static_cast<double>(sample.count());
    smoothed_ = platform::Duration{std::llround(blended)};
}

}  // namespace p2p::transport

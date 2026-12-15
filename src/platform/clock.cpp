#include "platform/clock.hpp"

namespace p2p::platform {

TimePoint SteadyClock::now() const {
    return std::chrono::time_point_cast<Duration>(std::chrono::steady_clock::now());
}

}  // namespace p2p::platform

#include "transport/net_sim.hpp"

#include <algorithm>
#include <array>

#include "wire/header.hpp"

namespace p2p::transport {

NetSim::NetSim(PacketIo& inner, const NetSimConfig& config)
    : inner_{inner}, config_{config}, rng_{config.seed} {}

void NetSim::send(const platform::Address& to, std::span<const std::byte> data) {
    if (!config_.outgoing) {
        inner_.send(to, data);
        return;
    }
    schedule(outgoing_, to, data);
}

std::optional<Received> NetSim::receive(std::span<std::byte> buffer) {
    if (!config_.incoming) {
        return inner_.receive(buffer);
    }

    // Pull everything the real link has into the simulated incoming queue.
    // One spare byte, like Endpoint's buffer, so an oversize datagram stays
    // detectable instead of being truncated to a "valid" size.
    std::array<std::byte, wire::kMaxPacketSize + 1> scratch{};
    while (auto got = inner_.receive(scratch)) {
        schedule(incoming_, got->from, std::span{scratch}.first(got->size));
    }

    // Hand back the earliest packet whose delay has elapsed.
    if (incoming_.empty() || incoming_.begin()->first > now_) {
        return std::nullopt;
    }
    auto node = incoming_.extract(incoming_.begin());
    const auto& packet = node.mapped();
    const std::size_t size = std::min(packet.data.size(), buffer.size());
    std::copy_n(packet.data.begin(), size, buffer.begin());
    ++stats_.delivered;
    return Received{packet.address, size};
}

void NetSim::update(platform::TimePoint now) {
    now_ = now;
    while (!outgoing_.empty() && outgoing_.begin()->first <= now_) {
        auto node = outgoing_.extract(outgoing_.begin());
        inner_.send(node.mapped().address, node.mapped().data);
        ++stats_.delivered;
    }
    inner_.update(now);
}

platform::TimePoint NetSim::next_deadline() const {
    auto deadline = inner_.next_deadline();
    if (!outgoing_.empty()) {
        deadline = std::min(deadline, outgoing_.begin()->first);
    }
    if (!incoming_.empty()) {
        deadline = std::min(deadline, incoming_.begin()->first);
    }
    return deadline;
}

void NetSim::schedule(Queue& queue, const platform::Address& address,
                      std::span<const std::byte> data) {
    if (chance(config_.loss)) {
        ++stats_.dropped;
        return;
    }
    const int copies = chance(config_.duplicate) ? 2 : 1;
    if (copies == 2) {
        ++stats_.duplicated;
    }
    for (int i = 0; i < copies; ++i) {
        queue.emplace(now_ + sample_delay(), Delayed{address, {data.begin(), data.end()}});
    }
}

platform::Duration NetSim::sample_delay() {
    auto delay = config_.latency;
    if (config_.jitter.count() > 0) {
        std::uniform_int_distribution<platform::Duration::rep> dist{-config_.jitter.count(),
                                                                    config_.jitter.count()};
        delay += platform::Duration{dist(rng_)};
    }
    return std::max(delay, platform::Duration{0});
}

bool NetSim::chance(double probability) {
    if (probability <= 0.0) {
        return false;
    }
    return std::uniform_real_distribution<double>{0.0, 1.0}(rng_) < probability;
}

}  // namespace p2p::transport

#include "client/puncher.hpp"

#include <algorithm>

#include "protocol/send.hpp"

namespace p2p::client {

Puncher::Puncher(transport::Endpoint& endpoint, std::uint32_t lobby_id,
                 const std::vector<platform::Address>& candidates, platform::TimePoint now,
                 PuncherConfig config)
    : endpoint_{endpoint},
      lobby_id_{lobby_id},
      config_{config},
      deadline_{now + config.timeout},
      next_probe_{now} {
    for (const auto& c : candidates) {
        if (c.ip() != 0 && c.port() != 0 && !is_candidate(c)) {
            candidates_.push_back(c);
        }
    }
    if (candidates_.empty()) {
        status_ = Status::TimedOut;  // nothing to try
    }
}

bool Puncher::is_candidate(const platform::Address& addr) const {
    return std::ranges::find(candidates_, addr) != candidates_.end();
}

void Puncher::tick(platform::TimePoint now) {
    if (status_ != Status::Punching) {
        return;
    }
    if (now >= deadline_) {
        status_ = Status::TimedOut;
        return;
    }
    if (now >= next_probe_) {
        probe_all(false);
        next_probe_ = now + config_.interval;
    }
}

bool Puncher::on_punch(const platform::Address& from, const protocol::Punch& punch) {
    if (punch.lobby_id != lobby_id_ || !is_candidate(from)) {
        return false;  // not ours: never answer strangers (no reflection)
    }
    if (!punch.reply) {
        // They can reach us. Answer, so they learn whether we can reach
        // them. A probe on its own proves only that direction: their
        // router may still drop everything we send (e.g. a symmetric NAT
        // that maps our packets to a port they never probed from).
        protocol::send_raw(endpoint_, from, protocol::Punch{.lobby_id = lobby_id_, .reply = true});
        return true;
    }
    // A reply means one of our probes got through and theirs came back:
    // the path works both ways.
    if (status_ == Status::Punching) {
        status_ = Status::Direct;
        direct_ = from;
    }
    return true;
}

void Puncher::probe_all(bool reply) {
    for (const auto& c : candidates_) {
        protocol::send_raw(endpoint_, c, protocol::Punch{.lobby_id = lobby_id_, .reply = reply});
        ++probes_sent_;
    }
}

}  // namespace p2p::client

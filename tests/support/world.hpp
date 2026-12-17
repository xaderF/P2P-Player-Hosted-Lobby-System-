#pragma once

// A tiny simulated world for app-level tests: matchmaker and clients on an
// in-memory network, driven by a FakeClock. Each node runs the same
// receive → events → tick → update sequence as the real main loops.

#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "client/app.hpp"
#include "client/relay_io.hpp"
#include "matchmaker/matchmaker_server.hpp"
#include "platform/clock.hpp"
#include "protocol/send.hpp"
#include "support/memory_network.hpp"
#include "transport/endpoint.hpp"
#include "transport/net_sim.hpp"

namespace p2p::test {

/// Address + network stack (MemoryIo → optional NetSim → RelayIo → Endpoint),
/// the same layering as peer_client's main().
class NetNode {
  public:
    NetNode(MemoryNetwork& net, platform::Address address,
            std::optional<transport::NetSimConfig> sim = std::nullopt,
            std::optional<platform::Address> matchmaker = std::nullopt)
        : address_{address},
          io_{net, address},
          netsim_{sim ? std::make_unique<transport::NetSim>(io_, *sim) : nullptr},
          relay_{netsim_ ? static_cast<transport::PacketIo&>(*netsim_) : io_, matchmaker},
          endpoint_{relay_} {}

    [[nodiscard]] const platform::Address& address() const noexcept { return address_; }
    transport::Endpoint& endpoint() noexcept { return endpoint_; }
    client::RelayIo& relay() noexcept { return relay_; }

  private:
    platform::Address address_;
    MemoryIo io_;
    std::unique_ptr<transport::NetSim> netsim_;
    client::RelayIo relay_;
    transport::Endpoint endpoint_;
};

class MatchmakerNode {
  public:
    MatchmakerNode(MemoryNetwork& net, platform::Address address,
                   matchmaker::MatchmakerConfig config = {})
        : node_{net, address},
          server_{config,
                  [this](const platform::Address& to, const protocol::Message& m) {
                      protocol::send_raw(node_.endpoint(), to, m);
                  },
                  [this](std::string_view line) { log_.emplace_back(line); }, 1234} {
        // The same fast paths as the real matchmaker.
        node_.endpoint().set_raw_handler([this](const platform::Address& from, std::uint8_t type,
                                                std::span<const std::byte> payload) {
            server_.handle(from, type, payload, now_);
        });
        server_.set_raw_send([this](const platform::Address& to, std::uint8_t type,
                                    std::span<const std::byte> payload) {
            node_.endpoint().send_raw(to, type, payload);
        });
    }

    void step(platform::TimePoint now) {
        now_ = now;
        node_.endpoint().receive_all(now);
        node_.endpoint().update(now);
        server_.sweep(now);
    }

    [[nodiscard]] const platform::Address& address() const noexcept { return node_.address(); }
    matchmaker::MatchmakerServer& server() noexcept { return server_; }
    [[nodiscard]] const std::vector<std::string>& log() const noexcept { return log_; }

  private:
    NetNode node_;
    matchmaker::MatchmakerServer server_;
    std::vector<std::string> log_;
    platform::TimePoint now_{};
};

class ClientNode {
  public:
    ClientNode(MemoryNetwork& net, platform::Address address, std::string name,
               std::optional<platform::Address> matchmaker,
               std::optional<transport::NetSimConfig> sim = std::nullopt, bool no_punch = false)
        : node_{net, address, sim, matchmaker},
          app_{node_.endpoint(),
               client::AppConfig{.name = std::move(name),
                                 .matchmaker = matchmaker,
                                 .private_address = address,
                                 .relay = &node_.relay(),
                                 .no_punch = no_punch},
               [this](client::LogLine line) { log_.push_back(std::move(line)); }} {}

    void step(platform::TimePoint now) {
        if (stopped_) {
            return;
        }
        node_.endpoint().receive_all(now);
        for (const auto& e : node_.endpoint().drain_events()) {
            app_.on_event(e, now);
        }
        app_.tick(now);
        node_.endpoint().update(now);
        for (const auto& e : node_.endpoint().drain_events()) {
            app_.on_event(e, now);
        }
    }

    /// Simulates the process being killed: it stops running entirely.
    void kill() noexcept { stopped_ = true; }

    client::App& app() noexcept { return app_; }
    transport::Endpoint& endpoint() noexcept { return node_.endpoint(); }
    client::RelayIo& relay() noexcept { return node_.relay(); }
    [[nodiscard]] const platform::Address& address() const noexcept { return node_.address(); }
    [[nodiscard]] const std::vector<client::LogLine>& log() const noexcept { return log_; }

    /// Whether any log line contains `text`.
    [[nodiscard]] bool saw(std::string_view text) const {
        return std::ranges::any_of(
            log_, [&](const auto& l) { return l.text.find(text) != std::string::npos; });
    }
    [[nodiscard]] std::size_t count(std::string_view text) const {
        return static_cast<std::size_t>(std::ranges::count_if(
            log_, [&](const auto& l) { return l.text.find(text) != std::string::npos; }));
    }
    /// All log lines, for failure messages.
    [[nodiscard]] std::string dump() const {
        std::string out;
        for (const auto& l : log_) {
            out += "    " + l.text + "\n";
        }
        return out;
    }

  private:
    NetNode node_;
    client::App app_;
    std::vector<client::LogLine> log_;
    bool stopped_ = false;
};

/// A bare transport endpoint with no app on top: for tests that need a
/// peer that misbehaves (connects but never speaks, sends forged packets).
class RawNode {
  public:
    RawNode(MemoryNetwork& net, platform::Address address) : node_{net, address} {}

    void step(platform::TimePoint now) {
        node_.endpoint().receive_all(now);
        node_.endpoint().update(now);
        for (auto& e : node_.endpoint().drain_events()) {
            events_.push_back(std::move(e));
        }
    }

    transport::Endpoint& endpoint() noexcept { return node_.endpoint(); }
    [[nodiscard]] const std::vector<transport::Event>& events() const noexcept { return events_; }

  private:
    NetNode node_;
    std::vector<transport::Event> events_;
};

/// Steps everything in lockstep on a shared FakeClock.
class World {
  public:
    MemoryNetwork net;
    platform::FakeClock clock;

    MatchmakerNode& add_matchmaker(platform::Address address) {
        matchmakers_.push_back(std::make_unique<MatchmakerNode>(net, address));
        return *matchmakers_.back();
    }

    /// Simulates a matchmaker crash and restart: same address, empty state.
    MatchmakerNode& restart_matchmaker(platform::Address address) {
        for (auto& m : matchmakers_) {
            if (m->address() == address) {
                m = std::make_unique<MatchmakerNode>(net, address);
                return *m;
            }
        }
        return add_matchmaker(address);
    }

    RawNode& add_raw(platform::Address address) {
        raws_.push_back(std::make_unique<RawNode>(net, address));
        return *raws_.back();
    }

    ClientNode& add_client(platform::Address address, std::string name,
                           std::optional<platform::Address> matchmaker,
                           std::optional<transport::NetSimConfig> sim = std::nullopt,
                           bool no_punch = false) {
        clients_.push_back(
            std::make_unique<ClientNode>(net, address, std::move(name), matchmaker, sim, no_punch));
        return *clients_.back();
    }

    void run(platform::Duration duration, platform::Duration step = std::chrono::milliseconds{5}) {
        const auto end = clock.now() + duration;
        while (clock.now() < end) {
            tick(step);
        }
    }

    template <typename Pred>
    bool run_until(Pred done, platform::Duration limit,
                   platform::Duration step = std::chrono::milliseconds{5}) {
        const auto end = clock.now() + limit;
        while (!done() && clock.now() < end) {
            tick(step);
        }
        return done();
    }

    [[nodiscard]] platform::TimePoint now() const { return clock.now(); }

  private:
    void tick(platform::Duration step) {
        clock.advance(step);
        for (auto& m : matchmakers_) {
            m->step(clock.now());
        }
        for (auto& c : clients_) {
            c->step(clock.now());
        }
        for (auto& r : raws_) {
            r->step(clock.now());
        }
    }

    std::vector<std::unique_ptr<MatchmakerNode>> matchmakers_;
    std::vector<std::unique_ptr<ClientNode>> clients_;
    std::vector<std::unique_ptr<RawNode>> raws_;
};

}  // namespace p2p::test

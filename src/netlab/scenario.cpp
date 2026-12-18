#include "netlab/scenario.hpp"

#include <poll.h>
#include <sys/wait.h>

#include <algorithm>
#include <array>
#include <csignal>
#include <iostream>
#include <utility>

namespace p2p::netlab {

using namespace std::chrono_literals;
using Clock = std::chrono::steady_clock;

Scenario::Scenario(std::string bin_dir, std::uint16_t base_port)
    : bin_dir_{std::move(bin_dir)}, base_port_{base_port} {}

void Scenario::spawn(const std::string& name, std::vector<std::string> argv) {
    if (children_.contains(name)) {
        fail("process '" + name + "' started twice");
    }
    auto process = Process::spawn(argv);
    if (!process) {
        fail("could not start " + argv[0] + ": " + process.error().message());
    }
    children_[name].process = std::make_unique<Process>(std::move(*process));
    order_.push_back(name);
}

void Scenario::matchmaker(const std::string& name, std::uint16_t port) {
    spawn(name, {bin_dir_ + "/src/matchmaker/matchmaker", "--port", std::to_string(port)});
    wait_for(name, "listening on");
}

void Scenario::client(const std::string& name, std::vector<std::string> args) {
    std::vector<std::string> argv{bin_dir_ + "/src/client/peer_client", "--headless", "--name",
                                  name};
    argv.insert(argv.end(), std::make_move_iterator(args.begin()),
                std::make_move_iterator(args.end()));
    spawn(name, std::move(argv));
}

std::string Scenario::matchmaker_address(std::uint16_t port) {
    return "127.0.0.1:" + std::to_string(port);
}

Scenario::Child& Scenario::child(const std::string& name) {
    const auto it = children_.find(name);
    if (it == children_.end()) {
        fail("no process named '" + name + "'");
    }
    return it->second;
}

void Scenario::say(const std::string& name, std::string_view line) {
    if (!child(name).process->write_line(line)) {
        fail(name + " is gone; could not type '" + std::string{line} + "'");
    }
}

std::size_t Scenario::count(const std::string& name, std::string_view text) const {
    const auto it = children_.find(name);
    if (it == children_.end()) {
        return 0;
    }
    return static_cast<std::size_t>(std::ranges::count_if(
        it->second.lines, [&](const std::string& l) { return l.contains(text); }));
}

void Scenario::wait_for(const std::string& name, std::string_view text,
                        std::chrono::milliseconds timeout, std::size_t count) {
    const std::size_t n = count;
    child(name);  // fail early on a typo
    const auto deadline = Clock::now() + timeout;
    while (this->count(name, text) < n) {
        const auto left =
            std::chrono::duration_cast<std::chrono::milliseconds>(deadline - Clock::now());
        if (left <= 0ms) {
            fail(name + " never printed '" + std::string{text} + "'" +
                 (n > 1 ? " " + std::to_string(n) + " times" : "") + " within " +
                 std::to_string(timeout.count()) + " ms");
        }
        pump(std::min(left, std::chrono::milliseconds{100}));
    }
}

void Scenario::expect_not(const std::string& name, std::string_view text) {
    pump(0ms);
    if (count(name, text) > 0) {
        fail(name + " printed '" + std::string{text} + "', which it shouldn't have");
    }
}

void Scenario::kill(const std::string& name) {
    auto& c = child(name);
    c.process->signal(SIGKILL);
    // Reap now, so the port is free and the death is final.
    for (int i = 0; i < 100 && !c.process->poll_exit(); ++i) {
        pump(10ms);
    }
}

void Scenario::interrupt(const std::string& name, std::chrono::milliseconds timeout) {
    child(name).process->signal(SIGINT);
    wait_exit(name, timeout);
}

void Scenario::wait_exit(const std::string& name, std::chrono::milliseconds timeout) {
    auto& c = child(name);
    const auto deadline = Clock::now() + timeout;
    while (!c.process->poll_exit()) {
        if (Clock::now() >= deadline) {
            fail(name + " didn't exit within " + std::to_string(timeout.count()) + " ms");
        }
        pump(20ms);
    }
    pump(0ms);  // its last words
    const int status = *c.process->poll_exit();
    if (!WIFEXITED(status) || WEXITSTATUS(status) != 0) {
        fail(name + " exited abnormally (wait status " + std::to_string(status) + ")");
    }
}

void Scenario::pause(std::chrono::milliseconds duration) {
    const auto until = Clock::now() + duration;
    for (auto now = Clock::now(); now < until; now = Clock::now()) {
        pump(std::chrono::duration_cast<std::chrono::milliseconds>(until - now));
    }
}

void Scenario::pump(std::chrono::milliseconds timeout) {
    std::vector<pollfd> fds;
    std::vector<Child*> owners;
    for (auto& [name, c] : children_) {
        for (const int fd : {c.process->stdout_fd(), c.process->stderr_fd()}) {
            if (fd >= 0) {
                fds.push_back(pollfd{.fd = fd, .events = POLLIN, .revents = 0});
                owners.push_back(&c);
            }
        }
    }
    if (fds.empty()) {
        return;
    }
    if (::poll(fds.data(), static_cast<nfds_t>(fds.size()), static_cast<int>(timeout.count())) <=
        0) {
        return;
    }
    for (std::size_t i = 0; i < fds.size(); ++i) {
        if (fds[i].revents == 0) {
            continue;
        }
        bool eof = false;
        for (auto& line : owners[i]->process->read_lines(fds[i].fd, eof)) {
            owners[i]->lines.push_back(std::move(line));
        }
    }
}

std::string Scenario::dump() const {
    std::string out;
    for (const auto& name : order_) {
        out += "--- " + name + "\n";
        for (const auto& line : children_.at(name).lines) {
            out += "    " + line + "\n";
        }
    }
    return out;
}

void Scenario::fail(const std::string& what) {
    throw ScenarioFailure{what};
}

bool run_scenario(const ScenarioDef& def, const std::string& bin_dir, std::uint16_t base_port) {
    const auto started = Clock::now();
    Scenario s{bin_dir, base_port};
    try {
        def.run(s);
    } catch (const ScenarioFailure& f) {
        std::cout << "FAIL " << def.name << ": " << f.what << "\n" << s.dump() << std::flush;
        return false;
    }
    const auto ms = std::chrono::duration_cast<std::chrono::milliseconds>(Clock::now() - started);
    std::cout << "PASS " << def.name << " (" << ms.count() << " ms): " << def.summary << "\n"
              << std::flush;
    return true;
}

// ---------------------------------------------------------------------------
// The scenarios (PLANNING.md Phase 8)
// ---------------------------------------------------------------------------

namespace {

constexpr std::array<const char*, 3> kPlayers = {"bob", "carol", "dave"};

/// alice hosts 'friday' through the matchmaker on port(0).
void host_friday(Scenario& s, std::vector<std::string> extra = {}) {
    s.matchmaker("mm", s.port(0));
    std::vector<std::string> args{"--matchmaker", Scenario::matchmaker_address(s.port(0)), "--port",
                                  std::to_string(s.port(1))};
    args.insert(args.end(), extra.begin(), extra.end());
    s.client("alice", std::move(args));
    s.wait_for("alice", "lobby browser");
    s.say("alice", "/create friday");
    s.wait_for("alice", "is listed");
}

void join_friday(Scenario& s, const std::string& name, std::vector<std::string> extra = {}) {
    std::vector<std::string> args{"--matchmaker", Scenario::matchmaker_address(s.port(0))};
    args.insert(args.end(), extra.begin(), extra.end());
    s.client(name, std::move(args));
    s.wait_for(name, "lobby browser");
    s.say(name, "/join friday");
    s.wait_for(name, "joined the lobby", 15s);
}

void four_players(Scenario& s) {
    host_friday(s);
    for (const auto& p : kPlayers) {
        join_friday(s, p);
    }
    for (const auto& p : kPlayers) {
        s.say(p, "/ready");
    }
    s.wait_for("alice", "dave is ready");
    s.wait_for("alice", "carol is ready");
    s.wait_for("alice", "bob is ready");
    s.say("alice", "/start");
    for (const auto& p : kPlayers) {
        s.wait_for(p, "the host started the game");
    }
    s.say("carol", "gg");
    for (const auto& p : {"alice", "bob", "dave"}) {
        s.wait_for(p, "<carol> gg");
    }
    s.say("bob", "/quit");
    s.wait_exit("bob");
    s.wait_for("alice", "bob left");
    s.wait_for("dave", "bob left");
}

void lossy_join(Scenario& s) {
    // 25% loss each way on every hop the joiner touches (matchmaker
    // requests, the punch, the handshake): retries carry it through.
    host_friday(s);
    join_friday(s, "bob",
                {"--simulate-loss", "25", "--simulate-lag", "30", "--simulate-jitter", "10"});
    for (int i = 1; i <= 5; ++i) {
        s.say("bob", "line " + std::to_string(i));
    }
    for (int i = 1; i <= 5; ++i) {
        s.wait_for("alice", "<bob> line " + std::to_string(i));
    }
}

void kill_host(Scenario& s) {
    host_friday(s);
    join_friday(s, "bob");
    join_friday(s, "carol");
    s.kill("alice");  // kill -9: no goodbye to anyone
    for (const auto& p : {"bob", "carol"}) {
        s.wait_for(p, "lost connection to host: timed out", 7s);
        s.wait_for(p, "back in the lobby browser");
    }
    // The matchmaker forgets the lobby once heartbeats stop for 15 s.
    s.wait_for("mm", "expired", 20s);
    s.say("bob", "/list");
    s.wait_for("bob", "no open lobbies");
}

void kick(Scenario& s) {
    host_friday(s);
    join_friday(s, "bob");
    join_friday(s, "carol");
    s.say("alice", "/kick bob");
    s.wait_for("bob", "you were kicked by the host");
    s.wait_for("carol", "bob was kicked by the host");
    s.say("bob", "/join friday");
    s.wait_for("bob", "you were kicked from this lobby");  // banned by address
    s.say("carol", "still here");
    s.wait_for("alice", "<carol> still here");
}

void matchmaker_restart(Scenario& s) {
    host_friday(s);
    join_friday(s, "bob");
    s.kill("mm");
    s.matchmaker("mm2", s.port(0));  // same address, empty memory
    // alice's next heartbeat is refused; she lists the lobby again.
    s.wait_for("alice", "registering it again", 15s);
    s.wait_for("alice", "is listed", 5s, 2);
    // The players already in the room never noticed.
    s.say("bob", "still connected");
    s.wait_for("alice", "<bob> still connected");
    // And new players find it on the new matchmaker.
    s.client("carol", {"--matchmaker", Scenario::matchmaker_address(s.port(0))});
    s.wait_for("carol", "lobby browser");
    s.say("carol", "/list");
    s.wait_for("carol", "friday  2/4");
    s.say("carol", "/join friday");
    s.wait_for("carol", "joined the lobby", 15s);
    s.interrupt("mm2");
}

}  // namespace

const std::vector<ScenarioDef>& scenarios() {
    static const std::vector<ScenarioDef> all = {
        {"4-players", "four players join, ready up, play, chat, and one quits", four_players},
        {"lossy-join", "a join over 25% loss each way, then in-order chat", lossy_join},
        {"kill-host", "kill -9 the host: players return to the browser, the lobby expires",
         kill_host},
        {"kick", "a kicked player is removed, told why, and can't rejoin", kick},
        {"matchmaker-restart", "the matchmaker restarts; the host re-lists without user action",
         matchmaker_restart},
    };
    return all;
}

}  // namespace p2p::netlab

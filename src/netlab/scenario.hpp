#pragma once

// A netlab scenario: real matchmaker and peer_client processes on loopback
// UDP, driven like a person at each keyboard. Every process's output is
// collected as it arrives; steps wait for a line to appear (with a
// timeout), type commands, and kill processes. On failure the scenario
// prints every process's output, then destroys them (SIGKILL + reap).

#include <chrono>
#include <cstdint>
#include <map>
#include <memory>
#include <string>
#include <string_view>
#include <vector>

#include "netlab/process.hpp"

namespace p2p::netlab {

/// Thrown by a failing step; caught by run_scenario.
struct ScenarioFailure {
    std::string what;
};

class Scenario {
  public:
    /// `bin_dir` is the build tree's root (holding src/client/peer_client
    /// and src/matchmaker/matchmaker); `base_port` the first UDP port to use.
    Scenario(std::string bin_dir, std::uint16_t base_port);

    /// Starts a named process. `args` follow the program path.
    void matchmaker(const std::string& name, std::uint16_t port);
    void client(const std::string& name, std::vector<std::string> args);

    /// Types `line` into `name`'s stdin.
    void say(const std::string& name, std::string_view line);
    /// Waits until `name` has printed a line containing `text` at least
    /// `count` times in total.
    void wait_for(const std::string& name, std::string_view text,
                  std::chrono::milliseconds timeout = std::chrono::seconds{10},
                  std::size_t count = 1);
    /// Fails if `name` printed `text` (checked against what's been read so far).
    void expect_not(const std::string& name, std::string_view text);
    /// SIGKILL: the process dies without a word.
    void kill(const std::string& name);
    /// SIGINT, then waits for a clean exit.
    void interrupt(const std::string& name,
                   std::chrono::milliseconds timeout = std::chrono::seconds{5});
    /// Waits for `name` to exit with status 0.
    void wait_exit(const std::string& name,
                   std::chrono::milliseconds timeout = std::chrono::seconds{5});
    /// Collects output for `duration` without waiting on anything.
    void pause(std::chrono::milliseconds duration);

    [[nodiscard]] std::uint16_t port(int offset) const noexcept {
        return static_cast<std::uint16_t>(base_port_ + offset);
    }
    [[nodiscard]] static std::string matchmaker_address(std::uint16_t port);
    [[nodiscard]] std::size_t count(const std::string& name, std::string_view text) const;

    /// Everything each process printed, for the failure report.
    [[nodiscard]] std::string dump() const;

  private:
    struct Child {
        std::unique_ptr<Process> process;
        std::vector<std::string> lines;
    };

    void spawn(const std::string& name, std::vector<std::string> argv);
    Child& child(const std::string& name);
    /// Reads every process's output, waiting at most `timeout` for some.
    void pump(std::chrono::milliseconds timeout);
    [[noreturn]] static void fail(const std::string& what);

    std::string bin_dir_;
    std::uint16_t base_port_;
    std::map<std::string, Child> children_;
    std::vector<std::string> order_;  // start order, for dump()
};

/// A named scenario and its steps.
struct ScenarioDef {
    std::string_view name;
    std::string_view summary;
    void (*run)(Scenario&);
};

[[nodiscard]] const std::vector<ScenarioDef>& scenarios();

/// Runs one scenario; prints PASS/FAIL. True on pass.
bool run_scenario(const ScenarioDef& def, const std::string& bin_dir, std::uint16_t base_port);

}  // namespace p2p::netlab

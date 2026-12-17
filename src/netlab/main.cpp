// netlab: runs multi-process scenarios (PLANNING.md Phase 8). Each scenario
// starts real matchmaker and peer_client processes on loopback UDP, types
// into them, kills them, and checks what they print.
//
//   netlab --list
//   netlab [--bin-dir <build dir>] [--port <base>] <scenario>... | all

#include <unistd.h>

#include <csignal>
#include <cstdlib>
#include <filesystem>
#include <iostream>
#include <random>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include "netlab/scenario.hpp"
#include "p2p/version.hpp"

namespace {

constexpr std::string_view kName = "netlab";

void print_usage(std::ostream& out) {
    out << "usage: " << kName << " [options] <scenario>... | all\n"
        << "\n"
        << "  --list            list the scenarios\n"
        << "  --bin-dir <dir>   build directory holding src/client and src/matchmaker\n"
        << "                    (default: the one this netlab was built in)\n"
        << "  --port <n>        first UDP port to use (default: random in 20000-40000)\n"
        << "  --help            show this message\n"
        << "  --version         print version and exit\n";
}

/// netlab lives at <build>/src/netlab/netlab.
std::string default_bin_dir(const char* argv0) {
    std::error_code ec;
    auto self = std::filesystem::canonical(argv0, ec);
    if (ec) {
        self = std::filesystem::absolute(argv0);
    }
    return self.parent_path().parent_path().parent_path().string();
}

}  // namespace

int main(int argc, char** argv) {
    const std::span<char*> args{argv, static_cast<std::size_t>(argc)};
    // A child that dies mid-write must not take us with it.
    std::signal(SIGPIPE, SIG_IGN);  // NOLINT(cert-err33-c)

    std::string bin_dir = default_bin_dir(args[0]);
    std::random_device rd;
    int base_port = std::uniform_int_distribution<int>{20000, 40000}(rd);
    std::vector<std::string_view> wanted;
    for (std::size_t i = 1; i < args.size(); ++i) {
        const std::string_view arg = args[i];
        if (arg == "--help" || arg == "-h") {
            print_usage(std::cout);
            return EXIT_SUCCESS;
        }
        if (arg == "--version") {
            std::cout << kName << " " << p2p::kVersion << "\n";
            return EXIT_SUCCESS;
        }
        if (arg == "--list") {
            for (const auto& s : p2p::netlab::scenarios()) {
                std::cout << s.name << "\t" << s.summary << "\n";
            }
            return EXIT_SUCCESS;
        }
        if (arg == "--bin-dir" && i + 1 < args.size()) {
            bin_dir = args[++i];
        } else if (arg == "--port" && i + 1 < args.size()) {
            base_port = std::atoi(args[++i]);  // NOLINT(cert-err34-c): checked below
            if (base_port < 1024 || base_port > 65000) {
                std::cerr << kName << ": --port must be 1024-65000\n";
                return 2;
            }
        } else if (arg.starts_with("-")) {
            std::cerr << kName << ": unknown option '" << arg << "'\n";
            print_usage(std::cerr);
            return 2;
        } else {
            wanted.push_back(arg);
        }
    }
    if (wanted.empty()) {
        std::cerr << kName << ": name a scenario (or 'all'); --list shows them\n";
        return 2;
    }

    std::vector<const p2p::netlab::ScenarioDef*> run;
    for (const auto name : wanted) {
        bool found = false;
        for (const auto& s : p2p::netlab::scenarios()) {
            if (name == "all" || name == s.name) {
                run.push_back(&s);
                found = true;
            }
        }
        if (!found) {
            std::cerr << kName << ": no scenario '" << name << "' (--list shows them)\n";
            return 2;
        }
    }

    int failed = 0;
    for (std::size_t i = 0; i < run.size(); ++i) {
        // Fresh ports for each scenario: a killed process's port may linger.
        const auto port = static_cast<std::uint16_t>(base_port + static_cast<int>(i) * 10);
        if (!p2p::netlab::run_scenario(*run[i], bin_dir, port)) {
            ++failed;
        }
    }
    std::cout << (failed == 0 ? "all " + std::to_string(run.size()) + " passed"
                              : std::to_string(failed) + " of " + std::to_string(run.size()) +
                                    " failed")
              << "\n";
    return failed == 0 ? EXIT_SUCCESS : EXIT_FAILURE;
}

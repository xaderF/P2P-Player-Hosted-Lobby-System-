// peer_client: Player app: host or join a lobby.
// Phase 0 stub: only --help and --version work. Real logic arrives in Phase 3.

#include <cstdlib>
#include <iostream>
#include <span>
#include <string_view>

#include "p2p/version.hpp"

namespace {

constexpr std::string_view kName = "peer_client";

void print_usage(std::ostream& out) {
    out << "usage: " << kName << " [options]\n"
        << "\n"
        << "  --help            show this message\n"
        << "  --version         print version and exit\n"
        << "  --headless        run without UI (not implemented yet)\n";
}

}  // namespace

int main(int argc, char** argv) {
    const std::span<char*> args{argv, static_cast<std::size_t>(argc)};

    for (const std::string_view arg : args.subspan(1)) {
        if (arg == "--help" || arg == "-h") {
            print_usage(std::cout);
            return EXIT_SUCCESS;
        }
        if (arg == "--version") {
            std::cout << kName << " " << p2p::kVersion << "\n";
            return EXIT_SUCCESS;
        }
        std::cerr << kName << ": unknown option '" << arg << "'\n";
        print_usage(std::cerr);
        return 2;
    }

    std::cout << kName << " " << p2p::kVersion << ": not implemented yet (Phase 3)\n";
    return EXIT_SUCCESS;
}

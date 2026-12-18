// The fuzz targets (fuzz/targets.hpp), run on every build: over a corpus
// of valid inputs, mutations of them, and seeded random bytes. Not a
// substitute for real fuzzing (preset `fuzz`), but it keeps the targets
// building and catches regressions in CI without a fuzzing toolchain.

#include <gtest/gtest.h>

#include <algorithm>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <random>
#include <vector>

#include "protocol/codec.hpp"
#include "targets.hpp"
#include "wire/buffer.hpp"
#include "wire/header.hpp"

namespace p2p::fuzz {
namespace {

std::vector<std::byte> random_bytes(std::mt19937& rng, std::size_t max_len) {
    std::uniform_int_distribution<std::size_t> len{0, max_len};
    std::uniform_int_distribution<int> byte{0, 255};
    std::vector<std::byte> out(len(rng));
    for (auto& b : out) {
        b = static_cast<std::byte>(byte(rng));
    }
    return out;
}

/// Flips, inserts or deletes a few bytes.
std::vector<std::byte> mutate(std::vector<std::byte> v, std::mt19937& rng) {
    std::uniform_int_distribution<int> byte{0, 255};
    for (int i = 0, n = std::uniform_int_distribution<int>{1, 4}(rng); i < n; ++i) {
        const auto op = std::uniform_int_distribution<int>{0, 2}(rng);
        const auto at =
            v.empty() ? 0 : std::uniform_int_distribution<std::size_t>{0, v.size() - 1}(rng);
        if (op == 0 && !v.empty()) {
            v[at] = static_cast<std::byte>(byte(rng));
        } else if (op == 1) {
            v.insert(v.begin() + static_cast<std::ptrdiff_t>(at),
                     static_cast<std::byte>(byte(rng)));
        } else if (!v.empty()) {
            v.erase(v.begin() + static_cast<std::ptrdiff_t>(at));
        }
    }
    return v;
}

/// [type][payload] for a spread of real messages.
std::vector<std::vector<std::byte>> message_corpus() {
    using namespace protocol;
    const std::vector<Message> samples = {
        Chat{.text = "hello"},
        PlayerInput{.buttons = 3},
        Snapshot{.tick = 9, .players = {{.player_id = 1, .x = 10, .y = 20}}},
        ListLobbies{.request_id = 1},
        RelayPacket{.peer = platform::Address::from_octets(1, 2, 3, 4, 5),
                    .packet = std::vector<std::byte>(wire::kHeaderSize, std::byte{1})},
        RetryPunch{},
    };
    std::vector<std::vector<std::byte>> out;
    for (const auto& m : samples) {
        auto bytes = encode(m);
        EXPECT_TRUE(bytes.has_value());
        std::vector<std::byte> v{static_cast<std::byte>(type_of(m))};
        v.insert(v.end(), bytes->begin(), bytes->end());
        out.push_back(std::move(v));
    }
    return out;
}

/// Every file in fuzz/corpus/<target>: inputs that once broke something
/// (named after the bug) plus anything worth keeping from fuzzing runs.
std::vector<std::vector<std::byte>> saved_corpus(const std::string& target) {
    std::vector<std::vector<std::byte>> out;
    const std::filesystem::path dir = std::filesystem::path{P2P_FUZZ_CORPUS_DIR} / target;
    if (!std::filesystem::exists(dir)) {
        return out;
    }
    for (const auto& entry : std::filesystem::directory_iterator{dir}) {
        std::ifstream in{entry.path(), std::ios::binary};
        const std::vector<char> raw{std::istreambuf_iterator<char>{in}, {}};
        std::vector<std::byte> bytes(raw.size());
        std::ranges::transform(raw, bytes.begin(),
                               [](char c) { return static_cast<std::byte>(c); });
        out.push_back(std::move(bytes));
    }
    return out;
}

TEST(FuzzReplay, SavedCorpus) {
    for (const auto& input : saved_corpus("decode")) {
        decode(input);
    }
    for (const auto& input : saved_corpus("header")) {
        header(input);
    }
    const auto conn = saved_corpus("connection");
    EXPECT_FALSE(conn.empty());
    for (const auto& input : conn) {
        connection(input);
    }
}

TEST(FuzzReplay, Decode) {
    std::mt19937 rng{1};
    const auto corpus = message_corpus();
    for (const auto& c : corpus) {
        decode(c);
        for (int i = 0; i < 2000; ++i) {
            decode(mutate(c, rng));
        }
    }
    for (int i = 0; i < 20000; ++i) {
        decode(random_bytes(rng, 64));
    }
}

TEST(FuzzReplay, Header) {
    std::mt19937 rng{2};
    std::array<std::byte, wire::kHeaderSize> valid{};
    wire::BufferWriter w{valid};
    wire::write_header(w, wire::PacketHeader{.type = 7, .flags = 1, .seq = 3, .salt = 4});
    for (int i = 0; i < 20000; ++i) {
        header(mutate({valid.begin(), valid.end()}, rng));
        header(random_bytes(rng, 24));
    }
}

TEST(FuzzReplay, Connection) {
    std::mt19937 rng{3};
    for (int i = 0; i < 600; ++i) {
        auto script = random_bytes(rng, 1500);
        if (!script.empty()) {
            script[0] = static_cast<std::byte>(i % 2);  // honest and hostile
        }
        connection(script);
    }
}

}  // namespace
}  // namespace p2p::fuzz

#include "client/options.hpp"
#include "client/app.hpp"

#include <gtest/gtest.h>

#include <vector>

namespace p2p::client {
namespace {

using namespace std::chrono_literals;

std::expected<Options, std::string> parse(std::vector<std::string_view> args) {
    return parse_options(args);
}

TEST(PollTimeout, SleepsUntilTheDeadlineRoundedUp) {
    const platform::TimePoint now{};
    EXPECT_EQ(poll_timeout(now + std::chrono::microseconds{2300}, now),
              std::chrono::milliseconds{3});
    EXPECT_EQ(poll_timeout(now + std::chrono::microseconds{300}, now),
              std::chrono::milliseconds{1});
}

TEST(PollTimeout, OverdueMeansDontSleep) {
    const platform::TimePoint now{std::chrono::seconds{1}};
    EXPECT_EQ(poll_timeout(platform::TimePoint::min(), now), std::chrono::milliseconds{0});
    EXPECT_EQ(poll_timeout(now, now), std::chrono::milliseconds{0});
}

TEST(PollTimeout, CappedSoAppTimersStillRun) {
    const platform::TimePoint now{};
    EXPECT_EQ(poll_timeout(platform::TimePoint::max(), now), std::chrono::milliseconds{100});
    EXPECT_EQ(poll_timeout(now + std::chrono::seconds{5}, now), std::chrono::milliseconds{100});
}

TEST(Options, Defaults) {
    const auto o = parse({});
    ASSERT_TRUE(o.has_value());
    EXPECT_FALSE(o->headless);
    EXPECT_EQ(o->name, "player");
    EXPECT_FALSE(o->port.has_value());
    EXPECT_FALSE(o->simulate.has_value());
    EXPECT_EQ(o->max_players, 4);
}

TEST(Options, HostMode) {
    const auto o =
        parse({"--headless", "--host", "--name", "alice", "--port", "7000", "--password", "pw"});
    ASSERT_TRUE(o.has_value()) << o.error();
    EXPECT_TRUE(o->headless);
    EXPECT_TRUE(o->host);
    EXPECT_EQ(o->name, "alice");
    EXPECT_EQ(o->port, 7000);
    EXPECT_EQ(o->password, "pw");
}

TEST(Options, ConnectAndMatchmakerAddresses) {
    const auto o = parse({"--connect", "127.0.0.1:7777", "--matchmaker", "10.0.0.1:9000"});
    ASSERT_TRUE(o.has_value()) << o.error();
    EXPECT_EQ(o->connect, platform::Address::loopback(7777));
    EXPECT_EQ(o->matchmaker, platform::Address::from_octets(10, 0, 0, 1, 9000));
}

TEST(Options, SimulationFlags) {
    const auto o =
        parse({"--simulate-loss", "20", "--simulate-lag", "120", "--simulate-jitter", "15"});
    ASSERT_TRUE(o.has_value()) << o.error();
    ASSERT_TRUE(o->simulate.has_value());
    EXPECT_DOUBLE_EQ(o->simulate->loss, 0.20);
    EXPECT_EQ(o->simulate->latency, platform::Duration{120ms});
    EXPECT_EQ(o->simulate->jitter, platform::Duration{15ms});
    EXPECT_TRUE(o->simulate->incoming);
    EXPECT_TRUE(o->simulate->outgoing);
}

TEST(Options, Errors) {
    for (const auto& args : std::vector<std::vector<std::string_view>>{
             {"--bogus"},
             {"--name"},                                 // missing value
             {"--name", ""},                             // empty name
             {"--name", "a-name-that-is-far-too-long"},  // > 16
             {"--port", "70000"},
             {"--port", "abc"},
             {"--connect", "localhost:7777"},
             {"--simulate-loss", "101"},
             {"--max-players", "5"},
             {"--host", "--connect", "1.2.3.4:5"},
         }) {
        EXPECT_FALSE(parse(args).has_value()) << args.front();
    }
}

TEST(Options, UsageMentionsEveryFlag) {
    const auto text = usage();
    for (const auto* flag : {"--headless", "--host", "--connect", "--matchmaker", "--name",
                             "--port", "--password", "--max-players", "--no-punch",
                             "--simulate-loss", "--simulate-lag", "--simulate-jitter"}) {
        EXPECT_NE(text.find(flag), std::string::npos) << flag;
    }
}

}  // namespace
}  // namespace p2p::client

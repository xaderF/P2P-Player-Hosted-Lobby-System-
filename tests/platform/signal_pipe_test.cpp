#include "platform/signal_pipe.hpp"

#include <gtest/gtest.h>

#include <csignal>

#include "platform/poller.hpp"

namespace p2p::platform {
namespace {

using namespace std::chrono_literals;

TEST(SignalPipe, SignalBecomesReadableFd) {
    auto pipe = SignalPipe::create({SIGUSR1});
    ASSERT_TRUE(pipe.has_value()) << pipe.error().message();

    Poller poller;
    poller.add(pipe->read_fd());
    ASSERT_EQ(*poller.wait(0ms), 0U);

    ASSERT_EQ(::raise(SIGUSR1), 0);  // handled: the process keeps running
    ASSERT_EQ(*poller.wait(1000ms), 1U);
    EXPECT_EQ(pipe->drain(), SIGUSR1);
    EXPECT_EQ(pipe->drain(), 0) << "drained";
}

TEST(SignalPipe, OnlyOneAtATime) {
    auto first = SignalPipe::create({SIGUSR1});
    ASSERT_TRUE(first.has_value());
    auto second = SignalPipe::create({SIGUSR2});
    ASSERT_FALSE(second.has_value());
    EXPECT_EQ(second.error(), std::make_error_code(std::errc::device_or_resource_busy));
}

TEST(SignalPipe, RestoresPreviousHandlerOnDestruction) {
    struct sigaction ignore {};
    ignore.sa_handler = SIG_IGN;
    struct sigaction saved {};
    ASSERT_EQ(::sigaction(SIGUSR2, &ignore, &saved), 0);
    {
        auto pipe = SignalPipe::create({SIGUSR2});
        ASSERT_TRUE(pipe.has_value());
        struct sigaction current {};
        ::sigaction(SIGUSR2, nullptr, &current);
        EXPECT_NE(current.sa_handler, SIG_IGN);
    }
    struct sigaction after {};
    ::sigaction(SIGUSR2, nullptr, &after);
    EXPECT_EQ(after.sa_handler, SIG_IGN);
    ::sigaction(SIGUSR2, &saved, nullptr);

    // And the slot is free again.
    EXPECT_TRUE(SignalPipe::create({SIGUSR2}).has_value());
}

}  // namespace
}  // namespace p2p::platform

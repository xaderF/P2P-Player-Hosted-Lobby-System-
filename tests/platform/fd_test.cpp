#include "platform/fd.hpp"

#include <fcntl.h>
#include <unistd.h>

#include <gtest/gtest.h>

#include <array>
#include <utility>

namespace p2p::platform {
namespace {

bool is_open(int fd) {
    return ::fcntl(fd, F_GETFD) != -1;
}

/// Two fresh descriptors from pipe(2).
std::array<int, 2> make_pipe() {
    std::array<int, 2> fds{};
    EXPECT_EQ(::pipe(fds.data()), 0);
    return fds;
}

TEST(Fd, DefaultIsInvalid) {
    const Fd fd;
    EXPECT_FALSE(fd.valid());
    EXPECT_EQ(fd.get(), -1);
}

TEST(Fd, ClosesOnDestruction) {
    const auto [r, w] = make_pipe();
    {
        const Fd read_end{r};
        const Fd write_end{w};
        EXPECT_TRUE(is_open(r));
    }
    EXPECT_FALSE(is_open(r));
    EXPECT_FALSE(is_open(w));
}

TEST(Fd, MoveTransfersOwnership) {
    const auto [r, w] = make_pipe();
    const Fd write_end{w};

    Fd a{r};
    Fd b{std::move(a)};
    EXPECT_FALSE(a.valid());  // NOLINT(bugprone-use-after-move): checking moved-from state
    EXPECT_EQ(b.get(), r);
    EXPECT_TRUE(is_open(r));

    Fd c;
    c = std::move(b);
    EXPECT_EQ(c.get(), r);
    EXPECT_TRUE(is_open(r));
}

TEST(Fd, MoveAssignClosesThePreviousDescriptor) {
    const auto [r1, w1] = make_pipe();
    const auto [r2, w2] = make_pipe();
    const Fd w1_owner{w1};
    const Fd w2_owner{w2};

    Fd target{r1};
    target = Fd{r2};
    EXPECT_FALSE(is_open(r1));
    EXPECT_TRUE(is_open(r2));
}

TEST(Fd, ReleaseGivesUpOwnership) {
    const auto [r, w] = make_pipe();
    const Fd write_end{w};
    int raw = -1;
    {
        Fd fd{r};
        raw = fd.release();
        EXPECT_FALSE(fd.valid());
    }
    EXPECT_TRUE(is_open(raw));
    ::close(raw);
}

}  // namespace
}  // namespace p2p::platform

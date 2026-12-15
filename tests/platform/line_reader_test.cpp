#include "platform/line_reader.hpp"

#include <unistd.h>

#include <gtest/gtest.h>

#include <array>
#include <string>

#include "platform/fd.hpp"

namespace p2p::platform {
namespace {

class LineReaderTest : public ::testing::Test {
  protected:
    LineReaderTest() {
        std::array<int, 2> fds{};
        EXPECT_EQ(::pipe(fds.data()), 0);
        read_end_.reset(fds[0]);
        write_end_.reset(fds[1]);
    }

    void write(std::string_view text) {
        ASSERT_EQ(::write(write_end_.get(), text.data(), text.size()),
                  static_cast<ssize_t>(text.size()));
    }

    Fd read_end_;
    Fd write_end_;
};

TEST_F(LineReaderTest, SplitsCompleteLines) {
    LineReader reader{read_end_.get()};
    write("hello\nworld\n");
    EXPECT_EQ(reader.read_available(), (std::vector<std::string>{"hello", "world"}));
    EXPECT_FALSE(reader.eof());
}

TEST_F(LineReaderTest, HoldsPartialLineUntilNewline) {
    LineReader reader{read_end_.get()};
    write("hel");
    EXPECT_TRUE(reader.read_available().empty());
    write("lo\n");
    EXPECT_EQ(reader.read_available(), (std::vector<std::string>{"hello"}));
}

TEST_F(LineReaderTest, StripsCarriageReturn) {
    LineReader reader{read_end_.get()};
    write("dos line\r\n");
    EXPECT_EQ(reader.read_available(), (std::vector<std::string>{"dos line"}));
}

TEST_F(LineReaderTest, EofFlushesFinalUnterminatedLine) {
    LineReader reader{read_end_.get()};
    write("last words");
    write_end_.reset();
    // One read() per call: the first returns the bytes, the next sees EOF
    // (poll() keeps reporting a closed pipe as readable, so the main loop
    // always makes that second call).
    EXPECT_TRUE(reader.read_available().empty());
    EXPECT_FALSE(reader.eof());
    EXPECT_EQ(reader.read_available(), (std::vector<std::string>{"last words"}));
    EXPECT_TRUE(reader.eof());
    EXPECT_TRUE(reader.read_available().empty());
}

TEST_F(LineReaderTest, OverlongLinesAreCut) {
    LineReader reader{read_end_.get()};
    for (int i = 0; i < 3; ++i) {
        write(std::string(4000, 'x'));
        (void)reader.read_available();
    }
    write("\n");
    const auto lines = reader.read_available();
    ASSERT_EQ(lines.size(), 1U);
    EXPECT_EQ(lines[0].size(), 4096U);
}

}  // namespace
}  // namespace p2p::platform

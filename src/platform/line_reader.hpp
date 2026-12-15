#pragma once

// Reads newline-terminated lines from a file descriptor (stdin) inside a
// poll() loop.
//
// The fd is NOT switched to non-blocking: stdin is usually shared with the
// user's shell, and changing its flags would leak into the shell after we
// exit. Instead, read_available() does exactly one read(), which cannot
// block when poll() has just reported the fd readable.

#include <string>
#include <vector>

namespace p2p::platform {

class LineReader {
  public:
    explicit LineReader(int fd) noexcept : fd_{fd} {}

    /// One read(); returns every complete line now available (without the
    /// trailing "\n" or "\r\n"). Call only after poll() reports the fd ready.
    std::vector<std::string> read_available();

    /// The other end closed (Ctrl+D, or the pipe feeding us ended).
    /// A final unterminated line is returned before eof() becomes true.
    [[nodiscard]] bool eof() const noexcept { return eof_; }

    [[nodiscard]] int fd() const noexcept { return fd_; }

  private:
    /// Lines longer than this are cut, so a stream without newlines cannot
    /// grow memory without bound.
    static constexpr std::size_t kMaxLine = 4096;

    int fd_;
    std::string partial_;
    bool eof_ = false;
};

}  // namespace p2p::platform

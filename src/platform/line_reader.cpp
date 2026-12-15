#include "platform/line_reader.hpp"

#include <unistd.h>

#include <array>
#include <cerrno>

namespace p2p::platform {

std::vector<std::string> LineReader::read_available() {
    std::vector<std::string> lines;
    if (eof_) {
        return lines;
    }

    std::array<char, 4096> buffer{};
    const ssize_t got = ::read(fd_, buffer.data(), buffer.size());
    if (got < 0) {
        if (errno == EINTR || errno == EAGAIN || errno == EWOULDBLOCK) {
            return lines;
        }
        eof_ = true;  // a broken stdin is treated like a closed one
    } else if (got == 0) {
        eof_ = true;
    }

    if (got > 0) {
        for (const char c : std::string_view{buffer.data(), static_cast<std::size_t>(got)}) {
            if (c == '\n') {
                if (!partial_.empty() && partial_.back() == '\r') {
                    partial_.pop_back();
                }
                lines.push_back(std::move(partial_));
                partial_.clear();
            } else if (partial_.size() < kMaxLine) {
                partial_.push_back(c);
            }
        }
    }

    if (eof_ && !partial_.empty()) {
        lines.push_back(std::move(partial_));
        partial_.clear();
    }
    return lines;
}

}  // namespace p2p::platform

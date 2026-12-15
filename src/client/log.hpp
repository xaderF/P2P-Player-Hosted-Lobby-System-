#pragma once

// What the client sessions report to whoever is displaying them: stdout in
// headless mode now, the raylib UI in Phase 6, a vector in tests.

#include <cstdint>
#include <functional>
#include <string>

namespace p2p::client {

struct LogLine {
    enum class Kind : std::uint8_t {
        Chat,   ///< "<name> text"
        Info,   ///< Joins, leaves, lobby lists, status.
        Error,  ///< Something failed.
    };
    Kind kind = Kind::Info;
    std::string text;
};

using LogSink = std::function<void(LogLine)>;

}  // namespace p2p::client

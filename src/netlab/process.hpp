#pragma once

// One child process for netlab: fork + exec with its stdin, stdout and
// stderr on pipes we hold. The parent writes commands to stdin (the
// headless client reads them like a terminal), reads output without
// blocking, signals it, and reaps it. Destroying a Process that is still
// running kills it with SIGKILL and reaps it, so a failed scenario never
// leaves strays behind.

#include <sys/types.h>

#include <expected>
#include <optional>
#include <string>
#include <string_view>
#include <system_error>
#include <vector>

#include "platform/fd.hpp"

namespace p2p::netlab {

class Process {
  public:
    /// Starts `argv[0]` (a path) with the rest as arguments.
    static std::expected<Process, std::error_code> spawn(const std::vector<std::string>& argv);

    Process(Process&& other) noexcept;
    Process& operator=(Process&&) = delete;
    Process(const Process&) = delete;
    Process& operator=(const Process&) = delete;
    ~Process();

    [[nodiscard]] pid_t pid() const noexcept { return pid_; }
    [[nodiscard]] int stdout_fd() const noexcept { return out_.get(); }
    [[nodiscard]] int stderr_fd() const noexcept { return err_.get(); }

    /// Writes `line` and a newline to the child's stdin. False if it's gone.
    bool write_line(std::string_view line);
    /// Sends `signal` (SIGKILL, SIGINT, ...). False if it already exited.
    bool signal(int signal) const;  // NOLINT(modernize-use-nodiscard): often fire-and-forget

    /// Reaps the child if it has exited, without blocking. The raw wait
    /// status once it has (see WIFEXITED etc.); nullopt while running.
    std::optional<int> poll_exit();
    [[nodiscard]] bool running() const noexcept { return !status_.has_value(); }

    /// Reads whatever `fd` (stdout_fd() or stderr_fd()) has, without
    /// blocking. Returns complete lines; keeps a partial one for later. Sets
    /// `eof` once the child closed it (its last partial line is returned)
    /// and closes our end: the fd accessor then returns -1.
    std::vector<std::string> read_lines(int fd, bool& eof);

  private:
    Process(pid_t pid, platform::Fd in, platform::Fd out, platform::Fd err) noexcept;

    pid_t pid_ = -1;
    platform::Fd in_;
    platform::Fd out_;
    platform::Fd err_;
    std::string out_partial_;
    std::string err_partial_;
    std::optional<int> status_;
};

}  // namespace p2p::netlab

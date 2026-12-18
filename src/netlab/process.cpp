#include "netlab/process.hpp"

#include <fcntl.h>
#include <sys/wait.h>
#include <unistd.h>

#include <array>
#include <cerrno>
#include <csignal>  // SIGKILL
#include <utility>

namespace p2p::netlab {

namespace {

std::error_code last_error() {
    return {errno, std::system_category()};
}

/// A pipe whose ends close on exec, so no child inherits another's pipes.
std::expected<std::pair<platform::Fd, platform::Fd>, std::error_code> make_pipe() {
    std::array<int, 2> fds{};
    if (::pipe(fds.data()) != 0) {
        return std::unexpected(last_error());
    }
    platform::Fd read_end{fds[0]};
    platform::Fd write_end{fds[1]};
    for (const int fd : fds) {
        if (::fcntl(fd, F_SETFD, FD_CLOEXEC) != 0) {
            return std::unexpected(last_error());
        }
    }
    return std::pair{std::move(read_end), std::move(write_end)};
}

bool set_nonblocking(int fd) {
    const int flags = ::fcntl(fd, F_GETFL);
    return flags >= 0 && ::fcntl(fd, F_SETFL, flags | O_NONBLOCK) == 0;
}

}  // namespace

std::expected<Process, std::error_code> Process::spawn(const std::vector<std::string>& argv) {
    if (argv.empty()) {
        return std::unexpected(std::make_error_code(std::errc::invalid_argument));
    }
    auto in = make_pipe();
    auto out = make_pipe();
    auto err = make_pipe();
    if (!in) {
        return std::unexpected(in.error());
    }
    if (!out) {
        return std::unexpected(out.error());
    }
    if (!err) {
        return std::unexpected(err.error());
    }

    // Build argv before forking: the child may only call async-signal-safe
    // functions, and allocating isn't one.
    std::vector<char*> args;
    args.reserve(argv.size() + 1);
    for (const auto& a : argv) {
        // execv's signature predates const; it doesn't write to them.
        // NOLINTNEXTLINE(cppcoreguidelines-pro-type-const-cast)
        args.push_back(const_cast<char*>(a.c_str()));
    }
    args.push_back(nullptr);

    const pid_t pid = ::fork();
    if (pid < 0) {
        return std::unexpected(last_error());
    }
    if (pid == 0) {
        // Child: wire the pipes to fds 0/1/2 (dup2 clears close-on-exec on
        // the copies), then become the program.
        if (::dup2(in->first.get(), STDIN_FILENO) < 0 ||
            ::dup2(out->second.get(), STDOUT_FILENO) < 0 ||
            ::dup2(err->second.get(), STDERR_FILENO) < 0) {
            ::_exit(126);
        }
        ::execv(args[0], args.data());
        constexpr std::string_view kMsg = "netlab: exec failed\n";
        [[maybe_unused]] const auto n = ::write(STDERR_FILENO, kMsg.data(), kMsg.size());
        ::_exit(127);
    }

    // Parent: keep our ends, drop the child's.
    platform::Fd stdin_w = std::move(in->second);
    platform::Fd stdout_r = std::move(out->first);
    platform::Fd stderr_r = std::move(err->first);
    if (!set_nonblocking(stdout_r.get()) || !set_nonblocking(stderr_r.get())) {
        const auto e = last_error();
        ::kill(pid, SIGKILL);
        ::waitpid(pid, nullptr, 0);
        return std::unexpected(e);
    }
    return Process{pid, std::move(stdin_w), std::move(stdout_r), std::move(stderr_r)};
}

Process::Process(pid_t pid, platform::Fd in, platform::Fd out, platform::Fd err) noexcept
    : pid_{pid}, in_{std::move(in)}, out_{std::move(out)}, err_{std::move(err)} {}

Process::Process(Process&& other) noexcept
    : pid_{std::exchange(other.pid_, -1)},
      in_{std::move(other.in_)},
      out_{std::move(other.out_)},
      err_{std::move(other.err_)},
      out_partial_{std::move(other.out_partial_)},
      err_partial_{std::move(other.err_partial_)},
      status_{std::exchange(other.status_, 0)} {}

Process::~Process() {
    if (pid_ > 0 && !status_) {
        ::kill(pid_, SIGKILL);
        ::waitpid(pid_, nullptr, 0);
    }
}

bool Process::write_line(std::string_view line) {
    if (!in_.valid()) {
        return false;
    }
    std::string data{line};
    data.push_back('\n');
    std::string_view rest{data};
    while (!rest.empty()) {
        const ssize_t n = ::write(in_.get(), rest.data(), rest.size());
        if (n < 0) {
            if (errno == EINTR) {
                continue;
            }
            return false;  // EPIPE: the child is gone (SIGPIPE is ignored)
        }
        rest.remove_prefix(static_cast<std::size_t>(n));
    }
    return true;
}

bool Process::signal(int signal) const {
    return pid_ > 0 && !status_ && ::kill(pid_, signal) == 0;
}

std::optional<int> Process::poll_exit() {
    if (!status_ && pid_ > 0) {
        int status = 0;
        if (::waitpid(pid_, &status, WNOHANG) == pid_) {
            status_ = status;
        }
    }
    return status_;
}

std::vector<std::string> Process::read_lines(int fd, bool& eof) {
    std::string& partial = fd == out_.get() ? out_partial_ : err_partial_;
    std::vector<std::string> lines;
    std::array<char, 4096> buf{};
    eof = false;
    for (;;) {
        const ssize_t n = ::read(fd, buf.data(), buf.size());
        if (n > 0) {
            partial.append(buf.data(), static_cast<std::size_t>(n));
            continue;
        }
        if (n == 0) {
            eof = true;
        } else if (errno == EINTR) {
            continue;
        }
        break;  // EOF, EAGAIN, or an error: done for now
    }
    std::size_t start = 0;
    for (std::size_t nl = partial.find('\n'); nl != std::string::npos;
         nl = partial.find('\n', start)) {
        lines.push_back(partial.substr(start, nl - start));
        start = nl + 1;
    }
    partial.erase(0, start);
    if (eof) {
        if (!partial.empty()) {
            lines.push_back(std::exchange(partial, {}));
        }
        // Closed for good: drop it, so poll() doesn't spin on the EOF.
        (fd == out_.get() ? out_ : err_).reset();
    }
    return lines;
}

}  // namespace p2p::netlab

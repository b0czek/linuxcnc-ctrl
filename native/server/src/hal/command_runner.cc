#include <fcntl.h>
#include <poll.h>
#include <signal.h>
#include <sys/wait.h>
#include <unistd.h>

#include <algorithm>
#include <array>
#include <cerrno>
#include <chrono>
#include <iostream>
#include <optional>
#include <string>
#include <system_error>
#include <utility>
#include <vector>

#include "hal/tool_process.hpp"
#include "linuxcnc_grpc/hal/commands.hpp"

namespace linuxcnc::server {
namespace {

// Output beyond this is dropped; halcmd's messages for one line are short.
constexpr std::size_t kMaxOutput = std::size_t{16} * 1024U;
constexpr auto kKillGrace = std::chrono::seconds(2);

void log(const std::string& message) {
  std::cerr << "linuxcnc-grpc-server: HAL command: " << message << '\n'
            << std::flush;
}

std::string trimmed(std::string text) {
  const auto end = text.find_last_not_of(" \t\r\n");
  text.erase(end == std::string::npos ? 0 : end + 1);
  return text;
}

std::string system_message(const std::string& what, int error) {
  return what + ": " + std::generic_category().message(error);
}

class Descriptor {
 public:
  explicit Descriptor(int fd = -1) noexcept : fd_(fd) {}
  ~Descriptor() { reset(); }
  Descriptor(const Descriptor&) = delete;
  Descriptor& operator=(const Descriptor&) = delete;
  int get() const noexcept { return fd_; }
  void reset() noexcept {
    if (fd_ != -1) ::close(fd_);
    fd_ = -1;
  }

 private:
  int fd_;
};

}  // namespace

HalCommandRunner::HalCommandRunner(std::filesystem::path ini_file,
                                   std::chrono::milliseconds line_timeout)
    : ini_file_(std::move(ini_file)), line_timeout_(line_timeout) {}

std::vector<HalCommandResult> HalCommandRunner::run(
    const std::vector<std::string>& lines, const std::stop_token& stop,
    const std::string& origin) const {
  std::vector<HalCommandResult> results;
  results.reserve(lines.size());
  bool rejected = false;
  for (const auto& line : lines) {
    auto& result = results.emplace_back();
    result.line = line;
    if (auto reason = reject_hal_command(line)) {
      result.outcome = HalCommandOutcome::Rejected;
      result.output = std::move(*reason);
      rejected = true;
    }
  }
  if (rejected) {
    for (const auto& result : results) {
      if (result.outcome == HalCommandOutcome::Rejected)
        log("rejected from " + origin + ": " + result.line + ": " +
            result.output);
    }
    return results;
  }

  for (auto& result : results) {
    if (stop.stop_requested()) break;
    log("running from " + origin + ": " + result.line);
    result = run_line(result.line);
    if (result.outcome == HalCommandOutcome::Succeeded) {
      log("succeeded: " + result.line);
    } else {
      log("failed: " + result.line +
          (result.output.empty() ? "" : ": " + result.output));
      break;
    }
  }
  return results;
}

HalCommandResult HalCommandRunner::run_line(const std::string& line) const {
  HalCommandResult result{line, HalCommandOutcome::Failed, {}};

  // The line goes into the input pipe before halcmd starts: it is shorter
  // than a pipe's buffer, and no write can then meet a closed reader.
  std::array<int, 2> input_pipe{};
  if (::pipe2(input_pipe.data(), O_CLOEXEC) != 0) {
    result.output = system_message("cannot create a pipe", errno);
    return result;
  }
  Descriptor input_read(input_pipe[0]);
  Descriptor input_write(input_pipe[1]);
  const std::string input = line + "\n";
  if (::write(input_write.get(), input.data(), input.size()) !=
      static_cast<ssize_t>(input.size())) {
    result.output = system_message("cannot pass the line to halcmd", errno);
    return result;
  }
  input_write.reset();

  std::array<int, 2> output_pipe{};
  if (::pipe2(output_pipe.data(), O_CLOEXEC) != 0) {
    result.output = system_message("cannot create a pipe", errno);
    return result;
  }
  Descriptor output_read(output_pipe[0]);
  Descriptor output_write(output_pipe[1]);

  std::vector<std::string> arguments{kHalcmdPath};
  if (!ini_file_.empty()) {
    arguments.emplace_back("-i");
    arguments.push_back(ini_file_.string());
  }
  arguments.emplace_back("-f");
  pid_t child = -1;
  const int spawned =
      spawn_hal_tool(arguments, &child, input_read.get(), output_write.get());
  input_read.reset();
  output_write.reset();
  if (spawned != 0) {
    result.output = system_message("cannot start halcmd", spawned);
    return result;
  }

  // Read until halcmd exits. A program halcmd starts may keep the pipe open
  // after it, so the exit, not the end of the output, ends the line.
  const auto deadline = std::chrono::steady_clock::now() + line_timeout_;
  std::optional<std::chrono::steady_clock::time_point> kill_at;
  bool killed = false;
  std::string output;
  int status = 0;
  bool exited = false;
  bool output_open = true;
  std::array<char, 4096> buffer{};
  while (!exited || output_open) {
    if (!exited) {
      const pid_t waited = ::waitpid(child, &status, WNOHANG);
      if (waited == child) {
        exited = true;
      } else if (waited < 0 && errno != EINTR) {
        result.output = system_message("cannot wait for halcmd", errno);
        return result;
      }
    }
    if (output_open) {
      // Once halcmd has exited, take only what is already in the pipe.
      pollfd readable{output_read.get(), POLLIN, 0};
      const int ready = ::poll(&readable, 1, exited ? 0 : 20);
      if (ready > 0) {
        const auto count =
            ::read(output_read.get(), buffer.data(), buffer.size());
        if (count > 0) {
          const auto room = kMaxOutput - std::min(kMaxOutput, output.size());
          output.append(buffer.data(),
                        std::min(room, static_cast<std::size_t>(count)));
        } else if (count == 0 || errno != EINTR) {
          output_open = false;
        }
      } else if (exited) {
        output_open = false;
      }
    } else {
      ::poll(nullptr, 0, 20);
    }
    if (exited) continue;
    const auto now = std::chrono::steady_clock::now();
    if (!kill_at && now >= deadline) {
      ::kill(-child, SIGTERM);
      kill_at = now + kKillGrace;
    } else if (kill_at && !killed && now >= *kill_at) {
      ::kill(-child, SIGKILL);
      killed = true;
    }
  }

  result.output = trimmed(std::move(output));
  if (kill_at) {
    if (!result.output.empty()) result.output += '\n';
    result.output += "halcmd did not finish within " +
                     std::to_string(line_timeout_.count()) +
                     " ms and was stopped";
  } else if (WIFEXITED(status) && WEXITSTATUS(status) == 0) {
    result.outcome = HalCommandOutcome::Succeeded;
  } else if (result.output.empty()) {
    result.output =
        WIFSIGNALED(status)
            ? "halcmd was killed by signal " + std::to_string(WTERMSIG(status))
            : "halcmd exited with status " +
                  std::to_string(WEXITSTATUS(status));
  }
  return result;
}

}  // namespace linuxcnc::server

#pragma once

#include <chrono>
#include <filesystem>
#include <optional>
#include <stop_token>
#include <string>
#include <string_view>
#include <vector>

namespace linuxcnc::server {

// The longest line halcmd reads as one command.
inline constexpr std::size_t kMaxHalCommandLength = 1024;

// Returns why `line` may not run as a live HAL command, or nothing when it
// may. A line is one halcmd command whose first word is net, linkpp, linkps,
// linksp, unlinkp, newsig, delsig, setp, sets, loadrt, unloadrt, addf or
// delf, written plainly so that no halcmd quoting or substitution can change
// it. loadrt and unloadrt name a module by a plain name, never a path. The
// remaining arguments are halcmd's to parse and judge.
std::optional<std::string> reject_hal_command(std::string_view line);

enum class HalCommandOutcome { Succeeded, Failed, Rejected, NotRun };

struct HalCommandResult {
  std::string line;
  HalCommandOutcome outcome = HalCommandOutcome::NotRun;
  // halcmd's standard output and error, or the rejection reason.
  std::string output;
};

/**
 * Runs accepted HAL command lines in the running HAL with LinuxCNC's halcmd,
 * one halcmd process per line, as `halcmd -i INI -f` reading the line from
 * standard input. halcmd therefore parses each line exactly as it parses a
 * HAL file line, including [SECTION]KEY substitution from the active INI.
 *
 * A batch runs only when every line is accepted, and stops at the first line
 * that fails or once `stop` is requested; later lines are NotRun. Each line
 * run, and its result, is logged to standard error with `origin`.
 *
 * Calls must not overlap: the caller serializes batches.
 */
class HalCommandRunner final {
 public:
  // An empty `ini_file` runs halcmd without -i.
  explicit HalCommandRunner(
      std::filesystem::path ini_file,
      std::chrono::milliseconds line_timeout = std::chrono::seconds(30));

  std::vector<HalCommandResult> run(const std::vector<std::string>& lines,
                                    const std::stop_token& stop,
                                    const std::string& origin) const;

 private:
  HalCommandResult run_line(const std::string& line) const;

  std::filesystem::path ini_file_;
  std::chrono::milliseconds line_timeout_;
};

}  // namespace linuxcnc::server

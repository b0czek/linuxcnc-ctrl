#pragma once

#include <array>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <deque>
#include <functional>
#include <mutex>
#include <string>
#include <utility>
#include <vector>

#include "linuxcnc_grpc/command_coordinator.hpp"

namespace linuxcnc::server {

namespace detail {
constexpr bool nml_serial_after(std::int32_t lhs, std::int32_t rhs) {
  return static_cast<std::int32_t>(static_cast<std::uint32_t>(lhs) -
                                   static_cast<std::uint32_t>(rhs)) > 0;
}
}  // namespace detail

struct NmlErrorEvent {
  std::int32_t type = 0;
  std::string message;
  // Serial of the command LinuxCNC was handling when it raised this error,
  // the same value an ExecuteCommand response reports as its command
  // sequence. Zero when LinuxCNC did not tie the error to a command.
  std::uint32_t command_sequence = 0;
};

enum class NmlCompletionRule {
  // A later echoed serial counts as completion. Used for commands task does
  // not queue behind other work.
  EchoAdvance,
  // Tool table edits and availability changes: task finishes them after it
  // may have read later commands and reports how in its list of finished
  // commands. A later echoed serial says nothing about them.
  FinishedReport,
  // MDI: once a later command was read, the MDI command completes only when
  // task is idle, so it is never reported done while its line still runs.
  IdleWhenOvertaken,
};

// Number of finished commands one LinuxCNC status reports
// (EMC_TASK_FINISHED_COMMANDS).
inline constexpr std::size_t kNmlFinishedCommands = 8;

// The command-relevant part of one LinuxCNC status read.
struct NmlCommandEcho {
  enum class State { Other, Done, Error };
  enum class Finished { None, Done, Error, Cancelled, Stale };
  struct FinishedCommand {
    std::int32_t serial = 0;
    Finished result = Finished::None;
  };
  std::int32_t serial = 0;
  State state = State::Other;
  // Newest first; serial 0 marks an unused entry.
  std::array<FinishedCommand, kNmlFinishedCommands> finished{};
  // The interpreter is idle with no MDI commands queued.
  bool idle = false;
};

// Resolves written NML commands from status reads and from the errors
// LinuxCNC raised while handling them.
//
// LinuxCNC stamps an operator error with the serial of the command it was
// planning or issuing, and writes it before the status of that task cycle. A
// caller that reads a status, drains the error channel into error_read(), and
// then calls observe() has every error stamped with a serial before it
// resolves the command from a status that echoes that serial or a later one.
//
// A command is rejected when an error stamped with its serial was read, even
// if the status has already moved on to a later command, or when the status
// echoes its serial with an error. Its failure message is the text of its
// stamped errors. It completes when the status echoes it as done, or, under
// NmlCompletionRule::EchoAdvance, has moved past it without either; under
// IdleWhenOvertaken, has moved past it and reports task idle. Under
// FinishedReport the status's list of finished commands decides once it
// names the command; until then a status that moved past it does not. A
// command reported Stale fails as CommandFailure::Stale, its stamped errors
// being the message. A timeout or a lost status channel fails it as
// CommandFailure::OutcomeUnknown, any other failure as NotApplied.
class NmlCommandCompletionTracker {
 public:
  using Completion = std::function<void()>;
  using Failure = std::function<void(std::string, CommandFailure)>;

  static constexpr const char* kRejectedMessage =
      "LinuxCNC rejected the command";
  // A command's serial is known only after it was written, and LinuxCNC may
  // reject it before track() runs. Stamped errors are kept this long for a
  // command that is not tracked yet.
  static constexpr std::chrono::seconds kUnclaimedErrorRetention{1};
  static constexpr std::size_t kMaxUnclaimedErrors = 256;

  explicit NmlCommandCompletionTracker(std::chrono::milliseconds timeout);

  void track(std::int32_t serial, Completion completed, Failure failed) {
    track(serial, NmlCompletionRule::EchoAdvance, std::move(completed),
          std::move(failed));
  }
  void track(std::int32_t serial, NmlCompletionRule rule, Completion completed,
             Failure failed);
  void channel_failed();
  // Records an error read from the error channel. command_serial is the
  // serial LinuxCNC stamped on it, or zero.
  void error_read(std::int32_t command_serial, std::string message);
  void observe(const NmlCommandEcho& echo);
  void tick();
  bool fresh() const;

 private:
  struct Pending {
    std::int32_t serial;
    NmlCompletionRule rule;
    std::chrono::steady_clock::time_point deadline;
    std::uint64_t after_observation;
    Completion completed;
    Failure failed;
  };

  struct CommandError {
    std::int32_t serial;
    std::string message;
    std::chrono::steady_clock::time_point read_at;
  };

  enum class Resolution {
    Pending,
    Completed,
    Rejected,
    Stale,
    Cancelled,
    TimedOut,
    Unavailable
  };

  struct Ready {
    Pending pending;
    Resolution resolution;
    std::string reason;
  };

  Resolution resolve(const Pending& pending,
                     std::chrono::steady_clock::time_point now,
                     std::string* reason);
  void collect_ready(std::chrono::steady_clock::time_point now,
                     std::vector<Ready>* ready);
  bool is_pending(std::int32_t serial) const;
  void forget_unclaimed_errors(std::chrono::steady_clock::time_point now);
  static void finish(const Ready& ready);

  mutable std::mutex mutex_;
  NmlCommandEcho latest_;
  std::vector<Pending> pending_;
  std::deque<CommandError> command_errors_;
  std::chrono::steady_clock::time_point observed_at_{};
  bool have_snapshot_ = false;
  bool channel_healthy_ = false;
  std::uint64_t observation_sequence_ = 0;
  std::chrono::milliseconds timeout_{};
};

}  // namespace linuxcnc::server

#pragma once

#include <array>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <functional>
#include <memory>
#include <optional>
#include <stop_token>
#include <string>
#include <vector>

#include "linuxcnc_grpc/command_coordinator.hpp"
#include "linuxcnc_grpc/linuxcnc/command_completion_tracker.hpp"

namespace linuxcnc::server {

// LinuxCNC's EMC_TASK_PLAN_OPEN::file is a LINELEN-sized C string.
inline constexpr std::size_t kNmlProgramPathCapacity = 255;

// Longest time later normal commands wait for a task-queued command when no
// command completion timeout is configured. A configured timeout replaces it.
inline constexpr std::chrono::seconds kNmlTaskQueuedHoldLimit{30};

namespace detail {
// LinuxCNC's RCS_STATUS and EMC_TASK_STATE values; nml_adapter.cc checks them
// against the LinuxCNC headers.
inline constexpr std::int32_t kNmlRcsStatusDone = 1;
inline constexpr std::int32_t kNmlRcsStatusError = 3;
inline constexpr std::int32_t kNmlTaskStateEstop = 1;
inline constexpr std::int32_t kNmlTaskStateOff = 3;
}  // namespace detail

enum class NmlCommandKind {
  SetTaskMode,
  SetTaskState,
  TaskPlanSynch,
  ProgramOpen,
  ProgramClose,
  Run,
  Pause,
  Resume,
  Step,
  Reverse,
  Forward,
  StopProgram,
  AbortTask,
  SetOptionalStop,
  SetBlockDelete,
  Mdi,
  SetTrajMode,
  SetMaxVelocity,
  SetFeedRate,
  SetSpindleOverride,
  OverrideLimits,
  TeleopEnable,
  SetFeedOverrideEnable,
  SetSpindleOverrideEnable,
  SetFeedHoldEnable,
  SetAdaptiveFeedEnable,
  HomeJoint,
  UnhomeJoint,
  SetMinPositionLimit,
  SetMaxPositionLimit,
  SpindleOn,
  SpindleIncrease,
  SpindleDecrease,
  SpindleOff,
  SpindleBrake,
  SetMist,
  SetFlood,
  LoadToolTable,
  SetDigitalOutput,
  SetAnalogOutput,
  SetDebugLevel,
  SendOperatorError,
  SendOperatorText,
  SendOperatorDisplay,
  SetRapidRate,
  SetJointAvailability,
  SetSpindleAvailability,
  ApplyToolChanges,
};

struct NmlPose {
  std::array<double, 9> values{};
};

struct NmlToolEntry {
  std::int32_t tool_no = 0;
  std::int32_t pocket_no = 0;
  NmlPose offset;
  NmlPose wear_offset;
  double diameter = 0.0;
  double front_angle = 0.0;
  double back_angle = 0.0;
  std::int32_t orientation = 0;
  std::string comment;
};

// One change of an ApplyToolChanges command. A put takes every field of
// `tool` but pocket_no; a delete only tool_no.
struct NmlToolChange {
  enum class Kind { Put, Delete };
  Kind kind = Kind::Put;
  NmlToolEntry tool;
};

struct NmlTaskStatus {
  std::int32_t mode = 0;
  std::int32_t state = 0;
  std::int32_t exec_state = 0;
  std::int32_t interp_state = 0;
  std::int32_t stop_state = 0;
  std::int32_t call_level = 0;
  std::int32_t motion_line = 0;
  std::int32_t current_line = 0;
  std::int32_t read_line = 0;
  bool optional_stop_state = false;
  bool block_delete_state = false;
  bool input_timeout = false;
  std::string file;
  std::string command;
  std::string ini_filename;
  NmlPose g5x_offset;
  std::int32_t g5x_index = 0;
  std::vector<NmlPose> g5x_offsets;
  std::vector<double> g5x_rotations;
  NmlPose g92_offset;
  NmlPose g28_position;
  NmlPose g30_position;
  double rotation_xy = 0.0;
  NmlPose tool_offset;
  std::vector<std::int32_t> active_g_codes;
  std::vector<std::int32_t> active_m_codes;
  std::vector<double> active_settings;
  std::int32_t program_units = 0;
  std::int32_t interpreter_error_code = 0;
  bool task_paused = false;
  double delay_left = 0.0;
  std::int32_t queued_mdi_commands = 0;
  std::int32_t hold_wait = 0;
};

struct NmlJointStatus {
  std::int32_t joint_type = 0;
  double units = 0.0;
  double backlash = 0.0;
  double min_position_limit = 0.0;
  double max_position_limit = 0.0;
  double min_ferror = 0.0;
  double max_ferror = 0.0;
  double ferror_current = 0.0;
  double ferror_high_mark = 0.0;
  double output = 0.0;
  double input = 0.0;
  double velocity = 0.0;
  bool in_position = false;
  bool homing = false;
  bool homed = false;
  bool fault = false;
  bool enabled = false;
  bool min_soft_limit = false;
  bool max_soft_limit = false;
  bool min_hard_limit = false;
  bool max_hard_limit = false;
  bool override_limits = false;
  bool available = true;
};

struct NmlAxisStatus {
  double min_position_limit = 0.0;
  double max_position_limit = 0.0;
  double velocity = 0.0;
};

struct NmlSpindleStatus {
  double speed = 0.0;
  double feedback = 0.0;
  double override_scale = 0.0;
  double css_maximum = 0.0;
  double css_factor = 0.0;
  std::int32_t direction = 0;
  bool brake = false;
  std::int32_t increasing = 0;
  bool enabled = false;
  std::int32_t orient_state = 0;
  std::int32_t orient_fault = 0;
  bool spindle_override_enabled = false;
  bool homed = false;
  bool available = true;
  double position = 0.0;
};

struct NmlTrajectoryStatus {
  double linear_units = 0.0;
  double angular_units = 0.0;
  double cycle_time = 0.0;
  std::int32_t joints = 0;
  std::int32_t spindles = 0;
  std::vector<std::int32_t> available_axes;
  std::int32_t mode = 0;
  bool enabled = false;
  bool in_position = false;
  std::int32_t queue = 0;
  std::int32_t active_queue = 0;
  bool queue_full = false;
  std::int32_t id = 0;
  bool paused = false;
  bool single_stepping = false;
  double feed_rate_override = 0.0;
  double rapid_rate_override = 0.0;
  NmlPose position;
  NmlPose actual_position;
  double acceleration = 0.0;
  double max_velocity = 0.0;
  double max_acceleration = 0.0;
  NmlPose probed_position;
  bool probe_tripped = false;
  bool probing = false;
  double probe_val = 0.0;
  std::int32_t kinematics_type = 0;
  std::int32_t motion_type = 0;
  double distance_to_go = 0.0;
  NmlPose dtg;
  double current_velocity = 0.0;
  bool feed_override_enabled = false;
  bool adaptive_feed_enabled = false;
  bool feed_hold_enabled = false;
};

struct NmlMotionStatus {
  NmlTrajectoryStatus traj;
  std::vector<NmlJointStatus> joints;
  std::vector<NmlAxisStatus> axes;
  std::vector<NmlSpindleStatus> spindles;
  std::vector<std::int32_t> digital_input;
  std::vector<std::int32_t> digital_output;
  std::vector<double> analog_input;
  std::vector<double> analog_output;
};

struct NmlIoStatus {
  std::int32_t pocket_prepped = 0;
  std::int32_t tool_in_spindle = 0;
  std::int32_t tool_from_pocket = 0;
  std::int32_t tool_prepped = 0;
  bool mist = false;
  bool flood = false;
  bool estop = false;
};

struct NmlCommand {
  NmlCommandKind kind = NmlCommandKind::StopProgram;
  std::int32_t integer = 0;
  std::int32_t integer2 = 0;
  double number = 0.0;
  double number2 = 0.0;
  bool boolean = false;
  std::string text;
  std::string path;
  NmlPose pose;
  // ApplyToolChanges: the changes, staged in a file for LinuxCNC; `integer`
  // and `integer2` are the tool table serial and epoch they were made
  // against (nml_tool_table_generation()).
  std::vector<NmlToolChange> tool_changes;
  // Preparation is restricted to bounded handoff work on the serialized
  // command worker. Completion/failure callbacks finalize external state.
  std::function<void(NmlCommand&)> prepare;
  std::function<void()> on_completed;
  std::function<void(CommandFailure)> on_failed;
};

// The tool_table_generation of LinuxCNC's tool table epoch and serial
// (EMC_TOOL_STAT::toolTableEpoch and toolTableSerial): the epoch in the high
// 32 bits, the serial's bits in the low 32.
constexpr std::int64_t nml_tool_table_generation(std::int32_t epoch,
                                                 std::int32_t serial) {
  return static_cast<std::int64_t>(
      (static_cast<std::uint64_t>(static_cast<std::uint32_t>(epoch)) << 32) |
      static_cast<std::uint32_t>(serial));
}
constexpr std::int32_t nml_tool_table_epoch(std::int64_t generation) {
  return static_cast<std::int32_t>(
      static_cast<std::uint32_t>(static_cast<std::uint64_t>(generation) >> 32));
}
constexpr std::int32_t nml_tool_table_serial(std::int64_t generation) {
  return static_cast<std::int32_t>(
      static_cast<std::uint32_t>(static_cast<std::uint64_t>(generation)));
}

namespace detail {
struct NmlCommandRouting {
  CommandPriority priority = CommandPriority::Normal;
  CommandHoldPolicy hold_policy = CommandHoldPolicy::Wait;
  // LinuxCNC finishes this command some cycles after reading it and reports
  // the result in its status's list of finished commands.
  bool task_queued = false;
  // An MDI line runs until the interpreter is idle again, also after task
  // has read later commands.
  bool idle_when_overtaken = false;

  NmlCompletionRule completion_rule() const {
    if (task_queued) return NmlCompletionRule::FinishedReport;
    if (idle_when_overtaken) return NmlCompletionRule::IdleWhenOvertaken;
    return NmlCompletionRule::EchoAdvance;
  }
};

// Later commands wait for a task-queued command, so they reach LinuxCNC once
// it has taken effect. Safety commands go first regardless.
// Abort, E-stop and machine off also cancel every command still queued here,
// so work requested before them never reaches LinuxCNC after them.
// Resume, Step and SpindleOff keep their queue position but pass a hold: task
// admits them during an availability operation, and a queued command cannot
// finish while the program is paused until Resume or Step is delivered.
inline NmlCommandRouting nml_command_routing(const NmlCommand& command) {
  NmlCommandRouting routing;
  switch (command.kind) {
    case NmlCommandKind::StopProgram:
    case NmlCommandKind::Pause:
      routing.priority = CommandPriority::Safety;
      break;
    case NmlCommandKind::AbortTask:
      routing.priority = CommandPriority::Interrupt;
      break;
    case NmlCommandKind::SetTaskState:
      if (command.integer == kNmlTaskStateEstop ||
          command.integer == kNmlTaskStateOff)
        routing.priority = CommandPriority::Interrupt;
      break;
    case NmlCommandKind::Resume:
    case NmlCommandKind::Step:
    case NmlCommandKind::SpindleOff:
      routing.hold_policy = CommandHoldPolicy::Bypass;
      break;
    case NmlCommandKind::Mdi:
      routing.idle_when_overtaken = true;
      break;
    case NmlCommandKind::LoadToolTable:
    case NmlCommandKind::ApplyToolChanges:
    case NmlCommandKind::SetJointAvailability:
    case NmlCommandKind::SetSpindleAvailability:
      routing.task_queued = true;
      break;
    default:
      break;
  }
  return routing;
}

// Finishes a command already written to LinuxCNC: defers its ticket to the
// tracker and, for a task-queued command, holds later normal commands until
// the ticket resolves. Must run inside the command's coordinator action.
inline void track_written_command(
    NmlCommandCompletionTracker* tracker, CommandContext& context, int serial,
    NmlCompletionRule rule, std::chrono::milliseconds completion_timeout,
    std::function<void()> on_completed,
    std::function<void(CommandFailure)> on_failed) {
  context.mark_accepted(static_cast<std::uint32_t>(serial));
  context.defer_completion();
  std::function<void()> release_hold = [] {};
  if (rule == NmlCompletionRule::FinishedReport) {
    release_hold = context.hold_normal_commands(
        completion_timeout > std::chrono::milliseconds::zero()
            ? completion_timeout
            : std::chrono::milliseconds(kNmlTaskQueuedHoldLimit));
  }
  tracker->track(
      serial, rule,
      [completed = context.mark_completed, failed = context.mark_failed,
       on_completed = std::move(on_completed), release_hold]() mutable {
        try {
          if (on_completed) on_completed();
          completed();
        } catch (const std::exception& error) {
          failed(error.what(), CommandFailure::NotApplied);
        } catch (...) {
          failed("command completion callback failed",
                 CommandFailure::NotApplied);
        }
        release_hold();
      },
      [failed = context.mark_failed, on_failed = std::move(on_failed),
       release_hold](std::string error, CommandFailure failure) mutable {
        try {
          if (on_failed) on_failed(failure);
        } catch (const std::exception& rollback_error) {
          error += "; rollback failed: ";
          error += rollback_error.what();
        } catch (...) {
          error += "; rollback failed";
        }
        failed(std::move(error), failure);
        release_hold();
      });
}

}  // namespace detail

struct NmlStatusSnapshot {
  std::int32_t echo_serial_number = 0;
  std::int32_t rcs_status = -1;
  // Task-queued commands LinuxCNC finished recently, newest first.
  std::array<NmlCommandEcho::FinishedCommand, kNmlFinishedCommands>
      finished_commands{};
  std::int32_t task_mode = 0;
  std::int32_t task_state = 0;
  std::int32_t exec_state = 0;
  std::int32_t interp_state = 0;
  std::int32_t stop_state = 0;
  std::int32_t current_line = 0;
  std::int32_t motion_line = 0;
  std::int32_t read_line = 0;
  bool optional_stop = false;
  bool block_delete = false;
  std::string file;
  std::string command;
  std::string ini_filename;
  std::int32_t debug = 0;
  std::int32_t motion_type = 0;
  std::vector<double> actual_position;
  NmlTaskStatus task_stat;
  NmlMotionStatus motion_stat;
  NmlIoStatus io_stat;
  std::vector<NmlToolEntry> tool_table;
  // Names the state of tool_table (nml_tool_table_generation()). Read before
  // tool_table, so the table is never older than the generation.
  std::int64_t tool_table_generation = 0;
};

struct NmlPositionSnapshot {
  std::array<double, 9> commanded{};
  std::array<double, 9> tool_offset{};
  std::int32_t motion_type = 0;
};

enum class NmlStatusPoll {
  Updated,
  Idle,
  Stale,
  Disconnected,
};

// Thin, transport-independent LinuxCNC NML boundary. The wire service maps
// protobuf commands/statuses to these value types; this class owns NML channel
// lifetime, serial command ordering, and completion observation.
class NmlAdapter {
 public:
  static constexpr std::int32_t kDigitalOutputLimit = 64;
  static constexpr std::int32_t kAnalogOutputLimit = 64;

  // ApplyToolChanges stages its change lists in `tool_changes_directory`,
  // which LinuxCNC must be able to read; leftovers there are removed.
  explicit NmlAdapter(std::string nml_file, std::size_t command_capacity = 128,
                      std::chrono::milliseconds command_completion_timeout = {},
                      std::filesystem::path tool_changes_directory = {});
  ~NmlAdapter();

  NmlAdapter(const NmlAdapter&) = delete;
  NmlAdapter& operator=(const NmlAdapter&) = delete;

  NmlStatusPoll poll_status(NmlStatusSnapshot* snapshot);
  // Reads only fields required by high-rate position acquisition and avoids
  // materializing joints, axes, spindles, I/O, and the tool table.
  NmlStatusPoll poll_position(NmlPositionSnapshot* snapshot);
  std::optional<NmlErrorEvent> poll_error();
  CommandSubmission submit(NmlCommand command, std::stop_token stop_token = {});

 private:
  struct Impl;
  std::unique_ptr<Impl> impl_;
};

}  // namespace linuxcnc::server

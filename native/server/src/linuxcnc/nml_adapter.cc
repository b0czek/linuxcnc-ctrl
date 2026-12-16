#include "linuxcnc_grpc/linuxcnc/nml_adapter.hpp"

#include <algorithm>
#include <array>
#include <cerrno>
#include <chrono>
#include <condition_variable>
#include <cstdio>
#include <cstring>
#include <deque>
#include <filesystem>
#include <mutex>
#include <stdexcept>
#include <thread>
#include <utility>

#include "linuxcnc_grpc/linuxcnc/command_completion_tracker.hpp"

#ifdef LINUXCNC_GRPC_HAS_NML
#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>

#include "cms.hh"
#include "emc.hh"
#include "emc_nml.hh"
#include "nml.hh"
#include "nml_oi.hh"
#include "rcs.hh"
#include "timer.hh"
#include "tool_changes.hh"
#include "tooldata.hh"

static_assert(linuxcnc::server::NmlAdapter::kDigitalOutputLimit ==
              EMCMOT_MAX_DIO);
static_assert(linuxcnc::server::NmlAdapter::kAnalogOutputLimit ==
              EMCMOT_MAX_AIO);
static_assert(linuxcnc::server::detail::kNmlRcsStatusDone ==
              static_cast<std::int32_t>(RCS_STATUS::DONE));
static_assert(linuxcnc::server::detail::kNmlRcsStatusError ==
              static_cast<std::int32_t>(RCS_STATUS::ERROR));
static_assert(linuxcnc::server::detail::kNmlTaskStateEstop ==
              static_cast<std::int32_t>(EMC_TASK_STATE::ESTOP));
static_assert(linuxcnc::server::detail::kNmlTaskStateOff ==
              static_cast<std::int32_t>(EMC_TASK_STATE::OFF));
#endif

namespace linuxcnc::server {

namespace {
// Name prefix of the change lists ApplyToolChanges stages.
constexpr char kStagedToolChanges[] = "tool-changes-";
}  // namespace

#ifdef LINUXCNC_GRPC_HAS_NML
namespace {
NmlPose from_emc_pose(const EmcPose& pose) {
  NmlPose result;
  result.values = {pose.tran.x, pose.tran.y, pose.tran.z, pose.a, pose.b,
                   pose.c,      pose.u,      pose.v,      pose.w};
  return result;
}

NmlJointStatus from_joint(const EMC_JOINT_STAT& source) {
  NmlJointStatus result;
  result.joint_type = source.jointType;
  result.units = source.units;
  result.backlash = source.backlash;
  result.min_position_limit = source.minPositionLimit;
  result.max_position_limit = source.maxPositionLimit;
  result.min_ferror = source.minFerror;
  result.max_ferror = source.maxFerror;
  result.ferror_current = source.ferrorCurrent;
  result.ferror_high_mark = source.ferrorHighMark;
  result.output = source.output;
  result.input = source.input;
  result.velocity = source.velocity;
  result.in_position = source.inpos;
  result.homing = source.homing;
  result.homed = source.homed;
  result.fault = source.fault;
  result.enabled = source.enabled;
  result.min_soft_limit = source.minSoftLimit;
  result.max_soft_limit = source.maxSoftLimit;
  result.min_hard_limit = source.minHardLimit;
  result.max_hard_limit = source.maxHardLimit;
  result.override_limits = source.overrideLimits;
  result.available = source.available;
  return result;
}

NmlAxisStatus from_axis(const EMC_AXIS_STAT& source) {
  return {source.minPositionLimit, source.maxPositionLimit, source.velocity};
}

NmlSpindleStatus from_spindle(const EMC_SPINDLE_STAT& source) {
  NmlSpindleStatus result;
  result.speed = source.speed;
  result.feedback = source.feedback;
  result.override_scale = source.spindle_scale;
  result.css_maximum = source.css_maximum;
  result.css_factor = source.css_factor;
  result.direction = source.direction;
  result.brake = source.brake;
  result.increasing = source.increasing;
  result.enabled = source.enabled;
  result.orient_state = source.orient_state;
  result.orient_fault = source.orient_fault;
  result.spindle_override_enabled = source.spindle_override_enabled;
  result.homed = source.homed;
  result.available = source.available;
  result.position = source.position;
  return result;
}

EmcPose to_emc_pose(const NmlPose& pose) {
  EmcPose result{};
  result.tran.x = pose.values[0];
  result.tran.y = pose.values[1];
  result.tran.z = pose.values[2];
  result.a = pose.values[3];
  result.b = pose.values[4];
  result.c = pose.values[5];
  result.u = pose.values[6];
  result.v = pose.values[7];
  result.w = pose.values[8];
  return result;
}

// Writes `changes` as a new file in `directory` for LinuxCNC to read: under
// a hidden temporary name, renamed once complete. Returns its path.
std::filesystem::path stage_tool_changes(
    const std::filesystem::path& directory,
    const std::vector<NmlToolChange>& changes) {
  std::vector<ToolChange> list;
  for (const auto& change : changes) {
    ToolChange value;
    value.toolno = change.tool.tool_no;
    if (change.kind == NmlToolChange::Kind::Delete) {
      value.kind = ToolChange::Kind::DELETE;
    } else {
      value.offset = to_emc_pose(change.tool.offset);
      value.wear_offset = to_emc_pose(change.tool.wear_offset);
      value.diameter = change.tool.diameter;
      value.frontangle = change.tool.front_angle;
      value.backangle = change.tool.back_angle;
      value.orientation = change.tool.orientation;
      value.comment = change.tool.comment;
    }
    list.push_back(std::move(value));
  }
  const std::string text = tool_changes_format(list);
  std::filesystem::create_directories(directory);
  std::string temporary =
      (directory / (std::string(".") + kStagedToolChanges + "XXXXXX")).string();
  const int fd = mkstemp(temporary.data());
  if (fd < 0)
    throw std::runtime_error("cannot create a tool change file in " +
                             directory.string());
  // LinuxCNC may run as another user of the same group.
  bool written = fchmod(fd, 0640) == 0;
  std::size_t offset = 0;
  while (written && offset < text.size()) {
    const auto count = ::write(fd, text.data() + offset, text.size() - offset);
    if (count < 0 && errno == EINTR) continue;
    written = count > 0;
    if (written) offset += static_cast<std::size_t>(count);
  }
  written = (close(fd) == 0) && written;
  const std::filesystem::path hidden(temporary);
  const auto staged = directory / hidden.filename().string().substr(1);
  if (!written || rename(temporary.c_str(), staged.c_str()) != 0) {
    unlink(temporary.c_str());
    throw std::runtime_error("cannot write a tool change file in " +
                             directory.string());
  }
  return staged;
}

void fill_tool(const CANON_TOOL_TABLE& source, NmlToolEntry* result) {
  result->tool_no = source.toolno;
  result->pocket_no = source.pocketno;
  result->offset = from_emc_pose(source.offset);
  result->wear_offset = from_emc_pose(source.wear_offset);
  result->diameter = source.diameter;
  result->front_angle = source.frontangle;
  result->back_angle = source.backangle;
  result->orientation = source.orientation;
  result->comment = source.comment;
}
}  // namespace
#endif

#ifdef LINUXCNC_GRPC_HAS_NML
namespace {
// Error-channel messages beyond this many unpublished are left in the
// channel.
constexpr std::size_t kMaxQueuedErrors = 256;

template <std::size_t Size>
std::string nml_text(const char (&source)[Size]) {
  return {source, static_cast<std::size_t>(
                      std::find(source, source + Size, '\0') - source)};
}

}  // namespace
#endif

struct NmlAdapter::Impl {
  explicit Impl(std::string path, std::size_t capacity,
                std::chrono::milliseconds completion_timeout,
                std::filesystem::path staging)
      : nml_file(std::move(path)),
        commands(capacity),
        command_completion_timeout(completion_timeout),
        tool_changes_directory(std::move(staging)) {}

  std::string nml_file;
  CommandCoordinator commands;
  std::chrono::milliseconds command_completion_timeout;
  std::filesystem::path tool_changes_directory;
#ifdef LINUXCNC_GRPC_HAS_NML
  struct RetryState {
    bool ready() const {
      return std::chrono::steady_clock::now() >= next_attempt;
    }
    void succeeded() {
      delay = std::chrono::milliseconds(100);
      next_attempt = {};
    }
    void failed() {
      next_attempt = std::chrono::steady_clock::now() + delay;
      delay = std::min(delay * 2, std::chrono::milliseconds(5000));
    }

    std::chrono::milliseconds delay{100};
    std::chrono::steady_clock::time_point next_attempt{};
  };

  template <typename Channel>
  class OwnedChannel {
   public:
    template <typename Factory>
    Channel* get(Factory&& factory) {
      if (channel_) return channel_.get();
      if (!retry_.ready()) return nullptr;
      channel_ = factory();
      if (!channel_ || !channel_->valid()) {
        failed();
        return nullptr;
      }
      retry_.succeeded();
      return channel_.get();
    }

    void failed() {
      channel_.reset();
      retry_.failed();
    }

   private:
    std::unique_ptr<Channel> channel_;
    RetryState retry_;
  };

  std::unique_ptr<RCS_CMD_CHANNEL> make_command_channel() const {
    if (nml_file.empty()) return {};
    return std::make_unique<RCS_CMD_CHANNEL>(emcFormat, "emcCommand", "xemc",
                                             nml_file.c_str());
  }

  std::unique_ptr<RCS_STAT_CHANNEL> make_status_channel() const {
    if (nml_file.empty()) return {};
    return std::make_unique<RCS_STAT_CHANNEL>(emcFormat, "emcStatus", "xemc",
                                              nml_file.c_str());
  }

  std::unique_ptr<NML> make_error_channel() const {
    if (nml_file.empty()) return {};
    return std::make_unique<NML>(emcFormat, "emcError", "xemc",
                                 nml_file.c_str());
  }

  // Each channel has exactly one owner: the command worker owns command,
  // while the service polling thread owns status, position status, and error.
  // Full status and high-rate position polling need independent NML readers so
  // that one reader cannot make a message appear old to the other. No channel
  // mutexes are needed.
  OwnedChannel<RCS_CMD_CHANNEL> command_channel;
  OwnedChannel<RCS_STAT_CHANNEL> status_channel;
  OwnedChannel<RCS_STAT_CHANNEL> position_status_channel;
  OwnedChannel<NML> error_channel;
  // Error-channel messages read but not yet returned by poll_error(), in
  // channel order. Owned by the polling thread.
  std::deque<NmlErrorEvent> errors;
  NmlCommandCompletionTracker completions{command_completion_timeout};

  void fail_status_channel() {
    status_channel.failed();
    completions.channel_failed();
  }

  // Reads one message from the error channel into the publication queue
  // and hands an error LinuxCNC tied to a command to command resolution.
  // Returns false when nothing was read.
  bool read_error() {
    if (errors.size() >= kMaxQueuedErrors) return false;
    auto* channel = error_channel.get([this] { return make_error_channel(); });
    if (!channel) return false;
    const auto type = channel->read();
    if (type == -1) {
      error_channel.failed();
      return false;
    }
    if (type == 0) return false;
    auto* address = channel->get_address();
    if (!address) {
      error_channel.failed();
      return false;
    }
    NmlErrorEvent event;
    event.type = static_cast<std::int32_t>(type);
    switch (type) {
      case EMC_OPERATOR_ERROR_TYPE: {
        const auto* error = static_cast<EMC_OPERATOR_ERROR*>(address);
        event.message = nml_text(error->error);
        event.command_sequence =
            static_cast<std::uint32_t>(error->command_serial);
        completions.error_read(error->command_serial, event.message);
        break;
      }
      case EMC_OPERATOR_TEXT_TYPE:
        event.message =
            nml_text(static_cast<EMC_OPERATOR_TEXT*>(address)->text);
        break;
      case EMC_OPERATOR_DISPLAY_TYPE:
        event.message =
            nml_text(static_cast<EMC_OPERATOR_DISPLAY*>(address)->display);
        break;
      case NML_ERROR_TYPE:
        event.message = nml_text(static_cast<NML_ERROR*>(address)->error);
        break;
      case NML_TEXT_TYPE:
        event.message = nml_text(static_cast<NML_TEXT*>(address)->text);
        break;
      case NML_DISPLAY_TYPE:
        event.message = nml_text(static_cast<NML_DISPLAY*>(address)->display);
        break;
      default: {
        char message[64] = {};
        std::snprintf(message, sizeof(message), "NML message type %d",
                      static_cast<int>(type));
        event.message = message;
        break;
      }
    }
    errors.push_back(std::move(event));
    return true;
  }

  bool write_command(RCS_CMD_MSG* message) {
    auto* channel =
        command_channel.get([this] { return make_command_channel(); });
    if (!channel) return false;
    if (channel->write(message) == 0) return true;
    command_channel.failed();
    return false;
  }

#endif
};

NmlAdapter::NmlAdapter(std::string nml_file, std::size_t command_capacity,
                       std::chrono::milliseconds command_completion_timeout,
                       std::filesystem::path tool_changes_directory)
    : impl_(std::make_unique<Impl>(std::move(nml_file), command_capacity,
                                   command_completion_timeout,
                                   std::move(tool_changes_directory))) {
  // Change lists left by a server that stopped before removing them.
  std::error_code error;
  if (impl_->tool_changes_directory.empty()) return;
  for (std::filesystem::directory_iterator
           entry(impl_->tool_changes_directory, error),
       end;
       !error && entry != end; entry.increment(error)) {
    const auto name = entry->path().filename().string();
    if (name.starts_with(kStagedToolChanges) ||
        name.starts_with(std::string(".") + kStagedToolChanges)) {
      std::error_code ignored;
      std::filesystem::remove(entry->path(), ignored);
    }
  }
}

NmlAdapter::~NmlAdapter() { impl_->commands.shutdown(); }

NmlStatusPoll NmlAdapter::poll_status(NmlStatusSnapshot* snapshot) {
#ifdef LINUXCNC_GRPC_HAS_NML
  if (!snapshot) return NmlStatusPoll::Disconnected;
  auto* channel = impl_->status_channel.get(
      [this] { return impl_->make_status_channel(); });
  if (!channel) {
    impl_->completions.channel_failed();
    return NmlStatusPoll::Disconnected;
  }
  const auto type = channel->peek();
  if (type == -1) {
    impl_->fail_status_channel();
    return NmlStatusPoll::Disconnected;
  }
  if (type != EMC_STAT_TYPE) {
    impl_->completions.tick();
    return impl_->completions.fresh() ? NmlStatusPoll::Idle
                                      : NmlStatusPoll::Stale;
  }
  auto* status = static_cast<EMC_STAT*>(channel->get_address());
  if (!status) {
    impl_->fail_status_channel();
    return NmlStatusPoll::Disconnected;
  }
  snapshot->echo_serial_number = status->echo_serial_number;
  snapshot->rcs_status = static_cast<std::int32_t>(status->status);
  static_assert(kNmlFinishedCommands == EMC_TASK_FINISHED_COMMANDS);
  for (std::size_t index = 0; index < kNmlFinishedCommands; ++index) {
    auto& finished = snapshot->finished_commands[index];
    finished.serial = status->task.finishedCommandSerial[index];
    switch (status->task.finishedCommandResult[index]) {
      case EMC_TASK_COMMAND_RESULT::DONE:
        finished.result = NmlCommandEcho::Finished::Done;
        break;
      case EMC_TASK_COMMAND_RESULT::ERROR:
        finished.result = NmlCommandEcho::Finished::Error;
        break;
      case EMC_TASK_COMMAND_RESULT::CANCELLED:
        finished.result = NmlCommandEcho::Finished::Cancelled;
        break;
      case EMC_TASK_COMMAND_RESULT::STALE:
        finished.result = NmlCommandEcho::Finished::Stale;
        break;
      case EMC_TASK_COMMAND_RESULT::NONE:
        finished.result = NmlCommandEcho::Finished::None;
        break;
    }
  }
  snapshot->task_mode = static_cast<std::int32_t>(status->task.mode);
  snapshot->task_state = static_cast<std::int32_t>(status->task.state);
  snapshot->exec_state = static_cast<std::int32_t>(status->task.execState);
  snapshot->interp_state = static_cast<std::int32_t>(status->task.interpState);
  snapshot->stop_state = static_cast<std::int32_t>(status->task.stopState);
  snapshot->current_line = status->task.currentLine;
  snapshot->motion_line = status->task.motionLine;
  snapshot->read_line = status->task.readLine;
  snapshot->optional_stop = status->task.optional_stop_state;
  snapshot->block_delete = status->task.block_delete_state;
  snapshot->file = status->task.file;
  snapshot->command = status->task.command;
  snapshot->ini_filename = status->task.ini_filename;
  snapshot->debug = status->debug;
  snapshot->motion_type = status->motion.traj.motion_type;
  snapshot->actual_position = {status->motion.traj.actualPosition.tran.x,
                               status->motion.traj.actualPosition.tran.y,
                               status->motion.traj.actualPosition.tran.z,
                               status->motion.traj.actualPosition.a,
                               status->motion.traj.actualPosition.b,
                               status->motion.traj.actualPosition.c,
                               status->motion.traj.actualPosition.u,
                               status->motion.traj.actualPosition.v,
                               status->motion.traj.actualPosition.w};
  auto& task = snapshot->task_stat;
  task.mode = snapshot->task_mode;
  task.state = snapshot->task_state;
  task.exec_state = snapshot->exec_state;
  task.interp_state = snapshot->interp_state;
  task.stop_state = snapshot->stop_state;
  task.call_level = status->task.callLevel;
  task.motion_line = status->task.motionLine;
  task.current_line = status->task.currentLine;
  task.read_line = status->task.readLine;
  task.optional_stop_state = status->task.optional_stop_state;
  task.block_delete_state = status->task.block_delete_state;
  task.input_timeout = status->task.input_timeout;
  task.file = status->task.file;
  task.command = status->task.command;
  task.ini_filename = status->task.ini_filename;
  task.g5x_offset = from_emc_pose(status->task.g5x_offset);
  task.g5x_index = status->task.g5x_index;
  task.g5x_offsets.clear();
  task.g5x_rotations.clear();
  for (const auto& pose : status->task.g5x_offsets)
    task.g5x_offsets.push_back(from_emc_pose(pose));
  for (const auto rotation : status->task.g5x_rotations)
    task.g5x_rotations.push_back(rotation);
  task.g92_offset = from_emc_pose(status->task.g92_offset);
  task.g28_position = from_emc_pose(status->task.g28_position);
  task.g30_position = from_emc_pose(status->task.g30_position);
  task.rotation_xy = status->task.rotation_xy;
  task.tool_offset = from_emc_pose(status->task.toolOffset);
  task.active_g_codes.assign(std::begin(status->task.activeGCodes),
                             std::end(status->task.activeGCodes));
  task.active_m_codes.assign(std::begin(status->task.activeMCodes),
                             std::end(status->task.activeMCodes));
  task.active_settings.assign(std::begin(status->task.activeSettings),
                              std::end(status->task.activeSettings));
  task.program_units = static_cast<std::int32_t>(status->task.programUnits);
  task.interpreter_error_code = status->task.interpreter_errcode;
  task.task_paused = status->task.task_paused;
  task.delay_left = status->task.delayLeft;
  task.queued_mdi_commands = status->task.queuedMDIcommands;
  task.hold_wait = static_cast<std::int32_t>(status->task.holdWait);

  auto& motion = snapshot->motion_stat;
  const auto& source_traj = status->motion.traj;
  auto& traj = motion.traj;
  traj.linear_units = source_traj.linearUnits;
  traj.angular_units = source_traj.angularUnits;
  traj.cycle_time = source_traj.cycleTime;
  traj.joints = source_traj.joints;
  traj.spindles = source_traj.spindles;
  traj.available_axes.clear();
  for (int index = 0; index < 9; ++index)
    if (source_traj.axis_mask & (1 << index))
      traj.available_axes.push_back(index);
  traj.mode = static_cast<std::int32_t>(source_traj.mode);
  traj.enabled = source_traj.enabled;
  traj.in_position = source_traj.inpos;
  traj.queue = source_traj.queue;
  traj.active_queue = source_traj.activeQueue;
  traj.queue_full = source_traj.queueFull;
  traj.id = source_traj.id;
  traj.paused = source_traj.paused;
  traj.single_stepping = source_traj.single_stepping;
  traj.feed_rate_override = source_traj.scale;
  traj.rapid_rate_override = source_traj.rapid_scale;
  traj.position = from_emc_pose(source_traj.position);
  traj.actual_position = from_emc_pose(source_traj.actualPosition);
  traj.acceleration = source_traj.acceleration;
  traj.max_velocity = source_traj.maxVelocity;
  traj.max_acceleration = source_traj.maxAcceleration;
  traj.probed_position = from_emc_pose(source_traj.probedPosition);
  traj.probe_tripped = source_traj.probe_tripped;
  traj.probing = source_traj.probing;
  traj.probe_val = source_traj.probeval;
  traj.kinematics_type = source_traj.kinematics_type;
  traj.motion_type = source_traj.motion_type;
  traj.distance_to_go = source_traj.distance_to_go;
  traj.dtg = from_emc_pose(source_traj.dtg);
  traj.current_velocity = source_traj.current_vel;
  traj.feed_override_enabled = source_traj.feed_override_enabled;
  traj.adaptive_feed_enabled = source_traj.adaptive_feed_enabled;
  traj.feed_hold_enabled = source_traj.feed_hold_enabled;
  motion.joints.clear();
  motion.axes.clear();
  motion.spindles.clear();
  for (const auto& joint : status->motion.joint)
    motion.joints.push_back(from_joint(joint));
  for (const auto& axis : status->motion.axis)
    motion.axes.push_back(from_axis(axis));
  for (const auto& spindle : status->motion.spindle)
    motion.spindles.push_back(from_spindle(spindle));
  motion.digital_input.assign(std::begin(status->motion.synch_di),
                              std::end(status->motion.synch_di));
  motion.digital_output.assign(std::begin(status->motion.synch_do),
                               std::end(status->motion.synch_do));
  motion.analog_input.assign(std::begin(status->motion.analog_input),
                             std::end(status->motion.analog_input));
  motion.analog_output.assign(std::begin(status->motion.analog_output),
                              std::end(status->motion.analog_output));
  snapshot->io_stat.pocket_prepped = status->io.tool.pocketPrepped;
  snapshot->io_stat.tool_prepped = status->io.tool.toolPrepped;
  snapshot->io_stat.tool_in_spindle = status->io.tool.toolInSpindle;
  snapshot->io_stat.tool_from_pocket = status->io.tool.toolFromPocket;
  snapshot->io_stat.mist = status->io.coolant.mist;
  snapshot->io_stat.flood = status->io.coolant.flood;
  snapshot->io_stat.estop = status->io.aux.estop;
  snapshot->tool_table_generation = nml_tool_table_generation(
      status->io.tool.toolTableEpoch, status->io.tool.toolTableSerial);
  snapshot->tool_table.clear();
  // The table as linuxcnc.stat.tool_table exports it, copied whole.
  if (tool_mmap_user() == 0) {
    std::array<CANON_TOOL_TABLE, CANON_POCKETS_MAX> table{};
    const int count = tooldata_get_all(table.data(), CANON_POCKETS_MAX);
    for (int index = 0; index < count; ++index) {
      NmlToolEntry value;
      fill_tool(table.at(static_cast<std::size_t>(index)), &value);
      snapshot->tool_table.push_back(std::move(value));
    }
  }
  // LinuxCNC writes the errors of a task cycle before the status of that
  // cycle. Draining the error channel after reading the status hands the
  // tracker every error stamped with a command this status reports on before
  // it resolves commands from it.
  while (impl_->read_error()) {
  }
  const auto rcs_status = snapshot->rcs_status;
  NmlCommandEcho echo{snapshot->echo_serial_number,
                      NmlCommandEcho::State::Other,
                      snapshot->finished_commands};
  if (rcs_status == static_cast<std::int32_t>(RCS_STATUS::DONE))
    echo.state = NmlCommandEcho::State::Done;
  else if (rcs_status == static_cast<std::int32_t>(RCS_STATUS::ERROR))
    echo.state = NmlCommandEcho::State::Error;
  echo.idle = snapshot->interp_state ==
                  static_cast<std::int32_t>(EMC_TASK_INTERP::IDLE) &&
              snapshot->task_stat.queued_mdi_commands == 0;
  impl_->completions.observe(echo);
  return NmlStatusPoll::Updated;
#else
  (void)snapshot;
  return NmlStatusPoll::Disconnected;
#endif
}

NmlStatusPoll NmlAdapter::poll_position(NmlPositionSnapshot* snapshot) {
#ifdef LINUXCNC_GRPC_HAS_NML
  if (!snapshot) return NmlStatusPoll::Disconnected;
  auto* channel = impl_->position_status_channel.get(
      [this] { return impl_->make_status_channel(); });
  if (!channel) return NmlStatusPoll::Disconnected;
  const auto type = channel->peek();
  if (type == -1) {
    impl_->position_status_channel.failed();
    return NmlStatusPoll::Disconnected;
  }
  if (type != EMC_STAT_TYPE)
    return impl_->completions.fresh() ? NmlStatusPoll::Idle
                                      : NmlStatusPoll::Stale;
  auto* status = static_cast<EMC_STAT*>(channel->get_address());
  if (!status) {
    impl_->position_status_channel.failed();
    return NmlStatusPoll::Disconnected;
  }
  const auto commanded = from_emc_pose(status->motion.traj.position);
  const auto offset = from_emc_pose(status->task.toolOffset);
  snapshot->commanded = commanded.values;
  snapshot->tool_offset = offset.values;
  snapshot->motion_type = status->motion.traj.motion_type;
  return NmlStatusPoll::Updated;
#else
  (void)snapshot;
  return NmlStatusPoll::Disconnected;
#endif
}

std::optional<NmlErrorEvent> NmlAdapter::poll_error() {
#ifdef LINUXCNC_GRPC_HAS_NML
  if (impl_->errors.empty() && !impl_->read_error()) return std::nullopt;
  auto event = std::move(impl_->errors.front());
  impl_->errors.pop_front();
  return event;
#else
  return std::nullopt;
#endif
}

CommandSubmission NmlAdapter::submit(
    // transfers ownership of both values into an asynchronous worker.
    // NOLINTNEXTLINE(performance-unnecessary-value-param): ownership transfer
    NmlCommand command,
    // NOLINTNEXTLINE(performance-unnecessary-value-param): see above.
    std::stop_token stop_token) {
#ifdef LINUXCNC_GRPC_HAS_NML
  const auto routing = detail::nml_command_routing(command);
  const bool safety_command = routing.priority != CommandPriority::Normal;
  // A command cancelled by a later Interrupt never runs its action, so undo
  // what was reserved for it here instead.
  CommandCancelHandler on_cancelled = [on_failed = command.on_failed] {
    if (on_failed) on_failed(CommandFailure::NotApplied);
  };
  return impl_->commands.submit_with_context(
      [this, command = std::move(command), safety_command,
       routing](CommandContext& context) mutable {
        const auto rollback = [&command] {
          if (command.on_failed) command.on_failed(CommandFailure::NotApplied);
        };
        try {
          // A request cancelled while it was still queued has not reached
          // LinuxCNC and can be dropped safely. After the first NML write
          // below, cancellation no longer participates in command completion.
          if (!safety_command && context.stop_token.stop_requested()) {
            throw std::runtime_error(
                "command cancelled before LinuxCNC acceptance");
          }
          if (command.prepare) command.prepare(command);
          std::unique_ptr<RCS_CMD_MSG> message;
          switch (command.kind) {
            case NmlCommandKind::SetTaskMode: {
              auto value = std::make_unique<EMC_TASK_SET_MODE>();
              value->mode = static_cast<EMC_TASK_MODE>(command.integer);
              message = std::move(value);
              break;
            }
            case NmlCommandKind::SetTaskState: {
              auto value = std::make_unique<EMC_TASK_SET_STATE>();
              value->state = static_cast<EMC_TASK_STATE>(command.integer);
              message = std::move(value);
              break;
            }
            case NmlCommandKind::TaskPlanSynch:
              message = std::make_unique<EMC_TASK_PLAN_SYNCH>();
              break;
            case NmlCommandKind::ProgramOpen: {
              auto value = std::make_unique<EMC_TASK_PLAN_OPEN>();
              if (command.path.size() >= kNmlProgramPathCapacity)
                throw std::runtime_error("program path too long");
              std::strncpy(value->file, command.path.c_str(),
                           sizeof(value->file) - 1);
              value->file[sizeof(value->file) - 1] = '\0';

              auto close = std::make_unique<EMC_TASK_PLAN_CLOSE>();
              if (!impl_->write_command(close.get()))
                throw std::runtime_error(
                    "failed to close the previous LinuxCNC program");
              message = std::move(value);
              break;
            }
            case NmlCommandKind::ProgramClose:
              message = std::make_unique<EMC_TASK_PLAN_CLOSE>();
              break;
            case NmlCommandKind::StopProgram:
              message = std::make_unique<EMC_TASK_PLAN_STOP>();
              break;
            case NmlCommandKind::Pause:
              message = std::make_unique<EMC_TASK_PLAN_PAUSE>();
              break;
            case NmlCommandKind::Resume:
              message = std::make_unique<EMC_TASK_PLAN_RESUME>();
              break;
            case NmlCommandKind::Step:
              message = std::make_unique<EMC_TASK_PLAN_STEP>();
              break;
            case NmlCommandKind::Reverse:
              message = std::make_unique<EMC_TASK_PLAN_REVERSE>();
              break;
            case NmlCommandKind::Forward:
              message = std::make_unique<EMC_TASK_PLAN_FORWARD>();
              break;
            case NmlCommandKind::AbortTask:
              message = std::make_unique<EMC_TASK_ABORT>();
              break;
            case NmlCommandKind::SetOptionalStop: {
              auto value = std::make_unique<EMC_TASK_PLAN_SET_OPTIONAL_STOP>();
              value->state = command.boolean;
              message = std::move(value);
              break;
            }
            case NmlCommandKind::SetBlockDelete: {
              auto value = std::make_unique<EMC_TASK_PLAN_SET_BLOCK_DELETE>();
              value->state = command.boolean;
              message = std::move(value);
              break;
            }
            case NmlCommandKind::Run: {
              auto value = std::make_unique<EMC_TASK_PLAN_RUN>();
              value->line = command.integer;
              message = std::move(value);
              break;
            }
            case NmlCommandKind::Mdi: {
              auto value = std::make_unique<EMC_TASK_PLAN_EXECUTE>();
              if (command.text.size() >= sizeof(value->command))
                throw std::runtime_error("MDI command too long");
              std::strncpy(value->command, command.text.c_str(),
                           sizeof(value->command) - 1);
              message = std::move(value);
              break;
            }
            case NmlCommandKind::SetTrajMode: {
              auto value = std::make_unique<EMC_TRAJ_SET_MODE>();
              value->mode = static_cast<EMC_TRAJ_MODE>(command.integer);
              message = std::move(value);
              break;
            }
            case NmlCommandKind::SetMaxVelocity: {
              auto value = std::make_unique<EMC_TRAJ_SET_MAX_VELOCITY>();
              value->velocity = command.number;
              message = std::move(value);
              break;
            }
            case NmlCommandKind::SetFeedRate: {
              auto value = std::make_unique<EMC_TRAJ_SET_SCALE>();
              value->scale = std::max(0.0, command.number);
              message = std::move(value);
              break;
            }
            case NmlCommandKind::SetRapidRate: {
              auto value = std::make_unique<EMC_TRAJ_SET_RAPID_SCALE>();
              value->scale = std::max(0.0, command.number);
              message = std::move(value);
              break;
            }
            case NmlCommandKind::SetSpindleOverride: {
              auto value = std::make_unique<EMC_TRAJ_SET_SPINDLE_SCALE>();
              value->scale = std::max(0.0, command.number);
              value->spindle = command.integer;
              message = std::move(value);
              break;
            }
            case NmlCommandKind::OverrideLimits: {
              auto value = std::make_unique<EMC_JOINT_OVERRIDE_LIMITS>();
              value->joint = 0;
              message = std::move(value);
              break;
            }
            case NmlCommandKind::TeleopEnable: {
              auto value = std::make_unique<EMC_TRAJ_SET_TELEOP_ENABLE>();
              value->enable = command.boolean ? 1 : 0;
              message = std::move(value);
              break;
            }
            case NmlCommandKind::SetFeedOverrideEnable: {
              auto value = std::make_unique<EMC_TRAJ_SET_FO_ENABLE>();
              value->mode = command.boolean ? 1 : 0;
              message = std::move(value);
              break;
            }
            case NmlCommandKind::SetSpindleOverrideEnable: {
              auto value = std::make_unique<EMC_TRAJ_SET_SO_ENABLE>();
              value->mode = command.boolean ? 1 : 0;
              message = std::move(value);
              break;
            }
            case NmlCommandKind::SetFeedHoldEnable: {
              auto value = std::make_unique<EMC_TRAJ_SET_FH_ENABLE>();
              value->mode = command.boolean ? 1 : 0;
              message = std::move(value);
              break;
            }
            case NmlCommandKind::SetAdaptiveFeedEnable: {
              auto value = std::make_unique<EMC_MOTION_ADAPTIVE>();
              value->status = command.boolean ? 1 : 0;
              message = std::move(value);
              break;
            }
            case NmlCommandKind::SetJointAvailability: {
              auto value = std::make_unique<EMC_JOINT_SET_AVAILABILITY>();
              value->joint = command.integer;
              value->available = command.boolean ? 1 : 0;
              message = std::move(value);
              break;
            }
            case NmlCommandKind::SetSpindleAvailability: {
              auto value = std::make_unique<EMC_SPINDLE_SET_AVAILABILITY>();
              value->spindle = command.integer;
              value->available = command.boolean ? 1 : 0;
              message = std::move(value);
              break;
            }
            case NmlCommandKind::HomeJoint: {
              auto value = std::make_unique<EMC_JOINT_HOME>();
              value->joint = command.integer;
              message = std::move(value);
              break;
            }
            case NmlCommandKind::UnhomeJoint: {
              auto value = std::make_unique<EMC_JOINT_UNHOME>();
              value->joint = command.integer;
              message = std::move(value);
              break;
            }
            case NmlCommandKind::SetMinPositionLimit: {
              auto value = std::make_unique<EMC_JOINT_SET_MIN_POSITION_LIMIT>();
              value->joint = command.integer;
              value->limit = command.number;
              message = std::move(value);
              break;
            }
            case NmlCommandKind::SetMaxPositionLimit: {
              auto value = std::make_unique<EMC_JOINT_SET_MAX_POSITION_LIMIT>();
              value->joint = command.integer;
              value->limit = command.number;
              message = std::move(value);
              break;
            }
            case NmlCommandKind::SpindleOn: {
              auto value = std::make_unique<EMC_SPINDLE_ON>();
              value->spindle = command.integer;
              value->speed = command.number;
              value->wait_for_spindle_at_speed = command.boolean ? 1 : 0;
              message = std::move(value);
              break;
            }
            case NmlCommandKind::SpindleIncrease: {
              auto value = std::make_unique<EMC_SPINDLE_INCREASE>();
              value->spindle = command.integer;
              message = std::move(value);
              break;
            }
            case NmlCommandKind::SpindleDecrease: {
              auto value = std::make_unique<EMC_SPINDLE_DECREASE>();
              value->spindle = command.integer;
              message = std::move(value);
              break;
            }
            case NmlCommandKind::SpindleOff: {
              auto value = std::make_unique<EMC_SPINDLE_OFF>();
              value->spindle = command.integer;
              message = std::move(value);
              break;
            }
            case NmlCommandKind::SpindleBrake:
              if (command.boolean) {
                auto value = std::make_unique<EMC_SPINDLE_BRAKE_ENGAGE>();
                value->spindle = command.integer;
                message = std::move(value);
              } else {
                auto value = std::make_unique<EMC_SPINDLE_BRAKE_RELEASE>();
                value->spindle = command.integer;
                message = std::move(value);
              }
              break;
            case NmlCommandKind::SetMist:
              if (command.boolean)
                message = std::make_unique<EMC_COOLANT_MIST_ON>();
              else
                message = std::make_unique<EMC_COOLANT_MIST_OFF>();
              break;
            case NmlCommandKind::SetFlood:
              if (command.boolean)
                message = std::make_unique<EMC_COOLANT_FLOOD_ON>();
              else
                message = std::make_unique<EMC_COOLANT_FLOOD_OFF>();
              break;
            case NmlCommandKind::LoadToolTable: {
              auto value = std::make_unique<EMC_TOOL_LOAD_TOOL_TABLE>();
              value->file[0] = '\0';
              message = std::move(value);
              break;
            }
            case NmlCommandKind::ApplyToolChanges: {
              if (impl_->tool_changes_directory.empty())
                throw std::runtime_error(
                    "no tool change directory is configured");
              const auto staged = stage_tool_changes(
                  impl_->tool_changes_directory, command.tool_changes);
              // LinuxCNC removes the file once it handled the command. It is
              // removed here too where LinuxCNC is known to be done with it:
              // it may lack the right to, or have dropped the command. While
              // the outcome is unknown LinuxCNC may still read it, so it is
              // left for LinuxCNC, or for the next server start.
              const auto remove_staged = [staged] {
                std::error_code ignored;
                std::filesystem::remove(staged, ignored);
              };
              command.on_completed = [then = std::move(command.on_completed),
                                      remove_staged] {
                remove_staged();
                if (then) then();
              };
              command.on_failed = [then = std::move(command.on_failed),
                                   remove_staged](CommandFailure failure) {
                if (failure != CommandFailure::OutcomeUnknown) remove_staged();
                if (then) then(failure);
              };
              auto value = std::make_unique<EMC_TOOL_APPLY_CHANGES>();
              if (staged.string().size() >= sizeof(value->file))
                throw std::runtime_error("tool change file path too long");
              std::strncpy(value->file, staged.c_str(),
                           sizeof(value->file) - 1);
              value->expected_serial = command.integer;
              value->expected_epoch = command.integer2;
              message = std::move(value);
              break;
            }
            case NmlCommandKind::SetDigitalOutput: {
              if (command.integer < 0 ||
                  command.integer >= NmlAdapter::kDigitalOutputLimit) {
                throw std::invalid_argument(
                    "digital output index is out of range");
              }
              auto value = std::make_unique<EMC_MOTION_SET_DOUT>();
              value->index = static_cast<unsigned char>(command.integer);
              value->start = value->end = command.boolean ? 1 : 0;
              value->now = 1;
              message = std::move(value);
              break;
            }
            case NmlCommandKind::SetAnalogOutput: {
              if (command.integer < 0 ||
                  command.integer >= NmlAdapter::kAnalogOutputLimit) {
                throw std::invalid_argument(
                    "analog output index is out of range");
              }
              auto value = std::make_unique<EMC_MOTION_SET_AOUT>();
              value->index = static_cast<unsigned char>(command.integer);
              value->start = value->end = command.number;
              value->now = 1;
              message = std::move(value);
              break;
            }
            case NmlCommandKind::SetDebugLevel: {
              auto value = std::make_unique<EMC_SET_DEBUG>();
              value->debug =
                  static_cast<unsigned>(std::max(0, command.integer));
              message = std::move(value);
              break;
            }
            case NmlCommandKind::SendOperatorError: {
              auto value = std::make_unique<EMC_OPERATOR_ERROR>();
              if (command.text.size() >= sizeof(value->error))
                throw std::runtime_error("operator message too long");
              std::strncpy(value->error, command.text.c_str(),
                           sizeof(value->error) - 1);
              message = std::move(value);
              break;
            }
            case NmlCommandKind::SendOperatorText: {
              auto value = std::make_unique<EMC_OPERATOR_TEXT>();
              if (command.text.size() >= sizeof(value->text))
                throw std::runtime_error("operator message too long");
              std::strncpy(value->text, command.text.c_str(),
                           sizeof(value->text) - 1);
              message = std::move(value);
              break;
            }
            case NmlCommandKind::SendOperatorDisplay: {
              auto value = std::make_unique<EMC_OPERATOR_DISPLAY>();
              if (command.text.size() >= sizeof(value->display))
                throw std::runtime_error("operator message too long");
              std::strncpy(value->display, command.text.c_str(),
                           sizeof(value->display) - 1);
              message = std::move(value);
              break;
            }
          }
          if (!message)
            throw std::runtime_error("unsupported LinuxCNC command");
          auto* command_message = message.get();
          {
            if (!impl_->write_command(command_message)) {
              throw std::runtime_error("failed to write LinuxCNC NML command");
            }
          }
          const int serial = command_message->serial_number;
          detail::track_written_command(
              &impl_->completions, context, serial, routing.completion_rule(),
              impl_->command_completion_timeout,
              std::move(command.on_completed), std::move(command.on_failed));
        } catch (...) {
          rollback();
          throw;
        }
      },
      stop_token, routing.priority, routing.hold_policy,
      std::move(on_cancelled));
#else
  (void)command;
  (void)stop_token;
  return {CommandSubmitStatus::Stopped, {}};
#endif
}

}  // namespace linuxcnc::server

#include <chrono>
#include <cstdint>
#include <iostream>
#include <string>
#include <thread>
#include <vector>

#include "grpc_live_support.hpp"

namespace grpc_live {
namespace {

using linuxcnc::v1::ApplyToolChangesRequest;
using linuxcnc::v1::LinuxCNCStat;
using linuxcnc::v1::PutTool;
using linuxcnc::v1::ToolEntry;

struct Applied {
  grpc::Status status;
  ExecuteCommandResponse response;
};

Applied apply(linuxcnc::v1::MachineService::Stub* machine,
              const ApplyToolChangesRequest& request) {
  grpc::ClientContext context;
  context.set_deadline(std::chrono::system_clock::now() +
                       std::chrono::seconds(10));
  Applied applied;
  applied.status =
      machine->ApplyToolChanges(&context, request, &applied.response);
  return applied;
}

// The entries of tool `tool_no`: its own and, while it is loaded, the
// spindle's copy.
std::vector<ToolEntry> entries(const LinuxCNCStat& status, int tool_no) {
  std::vector<ToolEntry> found;
  for (const auto& tool : status.tool_table())
    if (tool.tool_no() == tool_no) found.push_back(tool);
  return found;
}

PutTool put_from(const ToolEntry& tool) {
  PutTool put;
  put.set_tool_no(tool.tool_no());
  *put.mutable_offset() = tool.offset();
  *put.mutable_wear_offset() = tool.wear_offset();
  put.set_diameter(tool.diameter());
  put.set_front_angle(tool.front_angle());
  put.set_back_angle(tool.back_angle());
  put.set_orientation(tool.orientation());
  put.set_comment(tool.comment());
  return put;
}

PutTool put_tool(int tool_no, double z, const std::string& comment) {
  PutTool put;
  put.set_tool_no(tool_no);
  for (int axis = 0; axis < 9; ++axis) {
    put.mutable_offset()->add_values(axis == 2 ? z : 0.0);
    put.mutable_wear_offset()->add_values(axis == 0 ? 0.0625 : 0.0);
  }
  put.set_diameter(6.35);
  put.set_front_angle(95.0);
  put.set_back_angle(-5.0);
  put.set_orientation(2);
  put.set_comment(comment);
  return put;
}

void mdi(linuxcnc::v1::MachineService::Stub* machine, const char* command) {
  ExecuteCommandRequest request;
  request.mutable_mdi()->set_command(command);
  (void)execute_completed(machine, std::move(request));
}

LinuxCNCStat wait_for_generation_change(
    linuxcnc::v1::MachineService::Stub* machine, std::int64_t from) {
  const auto deadline =
      std::chrono::steady_clock::now() + std::chrono::seconds(5);
  while (true) {
    const auto status = get_status_with_retry(machine).status();
    if (status.tool_table_generation() != from ||
        std::chrono::steady_clock::now() > deadline)
      return status;
    std::this_thread::sleep_for(std::chrono::milliseconds(20));
  }
}

}  // namespace

void verify_tool_changes(linuxcnc::v1::MachineService::Stub* machine) {
  const auto unloaded_generation =
      get_status_with_retry(machine).status().tool_table_generation();
  mdi(machine, "T2 M6");
  const auto before = wait_for_generation_change(machine, unloaded_generation);
  live_require(before.io().tool().tool_in_spindle() == 2, "T2 is loaded");
  const auto generation = before.tool_table_generation();
  const auto tool1 = entries(before, 1);
  const auto tool2 = entries(before, 2);
  live_require(
      tool1.size() == 1 && tool2.size() == 2 && entries(before, 3).empty(),
      "the fixture table holds tools 1 and 2, with 2 loaded");

  ApplyToolChangesRequest unset;
  unset.set_expected_generation(generation);
  unset.add_changes();
  live_require(apply(machine, unset).status.error_code() ==
                   grpc::StatusCode::INVALID_ARGUMENT,
               "a change that sets no kind is refused");

  ApplyToolChangesRequest stale;
  stale.set_expected_generation(generation + 1);
  *stale.add_changes()->mutable_put_tool() = put_tool(3, -1.0, "stale");
  live_require(
      apply(machine, stale).status.error_code() == grpc::StatusCode::ABORTED,
      "changes made against another generation are refused");

  // Each batch puts tool 3, then makes one change LinuxCNC refuses.
  const auto refused_batch = [&](const char* description, auto second) {
    ApplyToolChangesRequest request;
    request.set_expected_generation(generation);
    *request.add_changes()->mutable_put_tool() = put_tool(3, -2.0, "refused");
    second(request.add_changes());
    const auto applied = apply(machine, request);
    if (!applied.status.ok() ||
        applied.response.status() != linuxcnc::v1::RCS_STATUS_ERROR ||
        applied.response.error().message().find("change 2") ==
            std::string::npos) {
      std::cerr << description << ": " << applied.status.error_message()
                << " / " << applied.response.error().message() << "\n";
      live_require(false, "a batch with a refused change fails, naming it");
    }
  };
  refused_batch("tool 0", [](auto* change) {
    *change->mutable_put_tool() = put_tool(0, 0.0, "");
  });
  refused_batch("comment of 40 bytes", [](auto* change) {
    *change->mutable_put_tool() = put_tool(4, 0.0, std::string(40, 'c'));
  });
  refused_batch("delete a missing tool", [](auto* change) {
    change->mutable_delete_tool()->set_tool_no(9);
  });
  refused_batch("delete the loaded tool", [](auto* change) {
    change->mutable_delete_tool()->set_tool_no(2);
  });

  // Puts of a new and of the loaded tool and a delete, in one publish: had
  // a refused batch changed the table, the generation would be further on.
  ApplyToolChangesRequest valid;
  valid.set_expected_generation(generation);
  *valid.add_changes()->mutable_put_tool() =
      put_tool(3, -12.345678901234567, "boring bar 3");
  *valid.add_changes()->mutable_put_tool() = put_tool(2, -7.5, "loaded");
  valid.add_changes()->mutable_delete_tool()->set_tool_no(1);
  const auto applied = apply(machine, valid);
  live_require(applied.status.ok() &&
                   applied.response.status() == linuxcnc::v1::RCS_STATUS_DONE,
               "a valid batch is applied");
  const auto after = wait_for_generation_change(machine, generation);
  live_require(after.tool_table_generation() == generation + 1,
               "the batch is published once, and refused batches never");
  const auto tool3 = entries(after, 3);
  live_require(
      tool3.size() == 1 && tool3[0].offset().values(2) == -12.345678901234567 &&
          tool3[0].wear_offset().values(0) == 0.0625 &&
          tool3[0].diameter() == 6.35 && tool3[0].front_angle() == 95.0 &&
          tool3[0].back_angle() == -5.0 && tool3[0].orientation() == 2 &&
          tool3[0].comment() == "boring bar 3",
      "a new tool has exactly the data put");
  live_require(entries(after, 1).empty(), "a deleted tool is gone");
  const auto loaded = entries(after, 2);
  live_require(loaded.size() == 2 && loaded[0].offset().values(2) == -7.5 &&
                   loaded[1].offset().values(2) == -7.5,
               "the loaded tool and its spindle copy are both changed");

  // Leave the table as the fixture had it.
  mdi(machine, "T0 M6");
  const auto unloaded = wait_for_generation_change(machine, generation + 1);
  ApplyToolChangesRequest restore;
  restore.set_expected_generation(unloaded.tool_table_generation());
  *restore.add_changes()->mutable_put_tool() = put_from(tool1[0]);
  *restore.add_changes()->mutable_put_tool() = put_from(tool2.back());
  restore.add_changes()->mutable_delete_tool()->set_tool_no(3);
  const auto restored = apply(machine, restore);
  live_require(restored.status.ok() &&
                   restored.response.status() == linuxcnc::v1::RCS_STATUS_DONE,
               "the fixture table is restored");
}

}  // namespace grpc_live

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
using linuxcnc::v1::ApplyToolChangesResponse;
using linuxcnc::v1::LinuxCNCStat;
using linuxcnc::v1::PutTool;
using linuxcnc::v1::ToolEntry;

struct Applied {
  grpc::Status status;
  ApplyToolChangesResponse response;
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

void require_applied(const Applied& applied, const char* description) {
  if (!applied.status.ok())
    std::cerr << description << ": " << applied.status.error_code() << " "
              << applied.status.error_message() << "\n";
  live_require(applied.status.ok(), description);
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

ApplyToolChangesRequest put_request(std::int64_t generation, PutTool put) {
  ApplyToolChangesRequest request;
  request.set_expected_generation(generation);
  *request.add_changes()->mutable_put_tool() = std::move(put);
  return request;
}

void mdi(linuxcnc::v1::MachineService::Stub* machine, const char* command) {
  ExecuteCommandRequest request;
  request.mutable_mdi()->set_command(command);
  (void)execute_completed(machine, std::move(request));
}

void machine_on_in_mdi(linuxcnc::v1::MachineService::Stub* machine) {
  // A server just started may not have read LinuxCNC's status yet.
  (void)get_status_with_retry(machine);
  std::vector<ExecuteCommandRequest> requests(3);
  requests[0].mutable_set_state()->set_state(
      linuxcnc::v1::TASK_STATE_ESTOP_RESET);
  requests[1].mutable_set_state()->set_state(linuxcnc::v1::TASK_STATE_ON);
  requests[2].mutable_set_task_mode()->set_mode(linuxcnc::v1::TASK_MODE_MDI);
  for (auto& request : requests) {
    request.set_wait_policy(linuxcnc::v1::WAIT_POLICY_COMPLETED);
    grpc::ClientContext context;
    context.set_deadline(std::chrono::system_clock::now() +
                         std::chrono::seconds(10));
    ExecuteCommandResponse response;
    const auto status = machine->ExecuteCommand(&context, request, &response);
    if (!status.ok() || response.status() != linuxcnc::v1::RCS_STATUS_DONE)
      std::cerr << request.ShortDebugString() << ": " << status.error_message()
                << " / " << response.ShortDebugString() << "\n";
    live_require(
        status.ok() && response.status() == linuxcnc::v1::RCS_STATUS_DONE,
        "the machine is on, in MDI mode");
  }
}

// The first status at `generation`, or the last read once 5 s passed.
LinuxCNCStat wait_for_generation(linuxcnc::v1::MachineService::Stub* machine,
                                 std::int64_t generation) {
  const auto deadline =
      std::chrono::steady_clock::now() + std::chrono::seconds(5);
  while (true) {
    const auto status = get_status_with_retry(machine).status();
    if (status.tool_table_generation() == generation ||
        std::chrono::steady_clock::now() > deadline)
      return status;
    std::this_thread::sleep_for(std::chrono::milliseconds(20));
  }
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

// Two lists made against the same generation reach LinuxCNC while it is
// still busy with a dwell, so both pass the server's check and LinuxCNC's
// own check must refuse the second. Returns the generation it leaves.
std::int64_t verify_concurrent_applies(
    linuxcnc::v1::MachineService::Stub* machine, std::int64_t generation) {
  ExecuteCommandRequest dwell;
  dwell.mutable_mdi()->set_command("G4 P1");
  (void)execute_accepted(machine, std::move(dwell));
  Applied first;
  Applied second;
  std::thread first_thread([&] {
    first =
        apply(machine, put_request(generation, put_tool(103, -4.0, "first")));
  });
  // The first must leave the server's queue (capacity 1) before the second
  // is submitted; the dwell keeps LinuxCNC from finishing it meanwhile.
  std::this_thread::sleep_for(std::chrono::milliseconds(200));
  std::thread second_thread([&] {
    second =
        apply(machine, put_request(generation, put_tool(103, -5.0, "second")));
  });
  first_thread.join();
  second_thread.join();
  require_applied(first, "the first of two concurrent lists is applied");
  live_require(second.status.error_code() == grpc::StatusCode::ABORTED,
               "LinuxCNC refuses the second list as stale");
  const auto after = wait_for_generation(machine, first.response.generation());
  const auto tool103 = entries(after, 103);
  live_require(after.tool_table_generation() == first.response.generation() &&
                   tool103.size() == 1 && tool103[0].comment() == "first",
               "the table holds exactly the first list");

  ApplyToolChangesRequest remove;
  remove.set_expected_generation(first.response.generation());
  remove.add_changes()->mutable_delete_tool()->set_tool_no(103);
  const auto removed = apply(machine, remove);
  require_applied(removed, "the concurrent test's tool goes");
  return removed.response.generation();
}

}  // namespace

void verify_tool_changes(linuxcnc::v1::MachineService::Stub* machine) {
  // Tool 1 is in every fixture table. Tool 102 is made here, to be deleted
  // later; tool 101 is added by the batch under test.
  const auto initial = get_status_with_retry(machine).status();
  const auto tool1 = entries(initial, 1);
  live_require(tool1.size() == 1 && entries(initial, 101).empty() &&
                   entries(initial, 102).empty() &&
                   entries(initial, 103).empty(),
               "the fixture table holds tool 1 and not 101 to 103");

  // Each response names the generation its list left, which the next list
  // can be made against without reading status.
  const auto set_up =
      apply(machine, put_request(initial.tool_table_generation(),
                                 put_tool(102, -3.0, "to delete")));
  require_applied(set_up, "a tool is added");
  live_require(set_up.response.generation() != initial.tool_table_generation(),
               "an applied list moves the generation on");
  const auto chained = apply(machine, put_request(set_up.response.generation(),
                                                  put_tool(102, -3.0, "")));
  require_applied(chained, "a list made against a response's generation");
  const auto added =
      wait_for_generation(machine, chained.response.generation());
  live_require(added.tool_table_generation() == chained.response.generation() &&
                   entries(added, 102).size() == 1 &&
                   entries(added, 102)[0].comment().empty(),
               "status reports the table at the generation the response named");

  const auto unloaded_generation =
      verify_concurrent_applies(machine, added.tool_table_generation());

  mdi(machine, "T1 M6");
  const auto before = wait_for_generation_change(machine, unloaded_generation);
  live_require(before.io().tool().tool_in_spindle() == 1 &&
                   entries(before, 102).size() == 1,
               "tool 1 is loaded and tool 102 is in the table");
  const auto generation = before.tool_table_generation();

  ApplyToolChangesRequest unset;
  unset.set_expected_generation(generation);
  unset.add_changes();
  live_require(apply(machine, unset).status.error_code() ==
                   grpc::StatusCode::INVALID_ARGUMENT,
               "a change that sets no kind is refused");

  live_require(
      apply(machine, put_request(generation + 1, put_tool(101, -1.0, "stale")))
              .status.error_code() == grpc::StatusCode::ABORTED,
      "changes made against another generation are refused");

  // Each batch puts tool 101, then makes one change LinuxCNC refuses.
  const auto refused_batch = [&](const char* description, auto second) {
    auto request = put_request(generation, put_tool(101, -2.0, "refused"));
    second(request.add_changes());
    const auto applied = apply(machine, request);
    if (applied.status.error_code() != grpc::StatusCode::FAILED_PRECONDITION ||
        applied.status.error_message().find("change 2") == std::string::npos) {
      std::cerr << description << ": " << applied.status.error_code() << " "
                << applied.status.error_message() << "\n";
      live_require(false, "a batch with a refused change fails, naming it");
    }
  };
  refused_batch("tool 0", [](auto* change) {
    *change->mutable_put_tool() = put_tool(0, 0.0, "");
  });
  refused_batch("comment of 40 bytes", [](auto* change) {
    *change->mutable_put_tool() = put_tool(103, 0.0, std::string(40, 'c'));
  });
  refused_batch("delete a missing tool", [](auto* change) {
    change->mutable_delete_tool()->set_tool_no(109);
  });
  refused_batch("delete the loaded tool", [](auto* change) {
    change->mutable_delete_tool()->set_tool_no(1);
  });

  // Puts of a new and of the loaded tool and a delete, in one publish: had
  // a refused batch changed the table, it would be at another generation.
  auto valid = put_request(
      generation, put_tool(101, -12.345678901234567, "boring bar 101"));
  *valid.add_changes()->mutable_put_tool() = put_tool(1, -7.5, "loaded");
  valid.add_changes()->mutable_delete_tool()->set_tool_no(102);
  const auto applied = apply(machine, valid);
  require_applied(applied, "a valid batch is applied");
  const auto after =
      wait_for_generation(machine, applied.response.generation());
  live_require(after.tool_table_generation() == applied.response.generation(),
               "refused batches left the table at the generation they found");
  const auto tool101 = entries(after, 101);
  live_require(
      tool101.size() == 1 &&
          tool101[0].offset().values(2) == -12.345678901234567 &&
          tool101[0].wear_offset().values(0) == 0.0625 &&
          tool101[0].diameter() == 6.35 && tool101[0].front_angle() == 95.0 &&
          tool101[0].back_angle() == -5.0 && tool101[0].orientation() == 2 &&
          tool101[0].comment() == "boring bar 101",
      "a new tool has exactly the data put");
  live_require(entries(after, 102).empty(), "a deleted tool is gone");
  const auto loaded = entries(after, 1);
  live_require(loaded.size() == 2 && loaded[0].offset().values(2) == -7.5 &&
                   loaded[1].offset().values(2) == -7.5,
               "the loaded tool and its spindle copy are both changed");

  // Leave the table as the fixture had it.
  mdi(machine, "T0 M6");
  const auto unloaded =
      wait_for_generation_change(machine, applied.response.generation());
  auto restore =
      put_request(unloaded.tool_table_generation(), put_from(tool1[0]));
  restore.add_changes()->mutable_delete_tool()->set_tool_no(101);
  require_applied(apply(machine, restore), "the fixture table is restored");
}

int probe_tools_before_restart(const std::string& endpoint) {
  const auto machine =
      linuxcnc::v1::MachineService::NewStub(make_channel(endpoint));
  machine_on_in_mdi(machine.get());
  mdi(machine.get(), "T1 M6");
  const auto deadline =
      std::chrono::steady_clock::now() + std::chrono::seconds(5);
  auto status = get_status_with_retry(machine.get()).status();
  while (status.io().tool().tool_in_spindle() != 1 &&
         std::chrono::steady_clock::now() < deadline) {
    std::this_thread::sleep_for(std::chrono::milliseconds(20));
    status = get_status_with_retry(machine.get()).status();
  }
  live_require(status.io().tool().tool_in_spindle() == 1, "tool 1 is loaded");
  std::cout << "LIVE_TOOL_GENERATION=" << status.tool_table_generation()
            << "\n";
  return 0;
}

// LinuxCNC was restarted after probe_tools_before_restart() loaded tool 1 at
// generation `before`: it starts with the spindle empty while the tool
// database still records tool 1 as loaded.
int probe_tools_after_restart(const std::string& endpoint,
                              std::int64_t before) {
  const auto machine =
      linuxcnc::v1::MachineService::NewStub(make_channel(endpoint));
  machine_on_in_mdi(machine.get());
  const auto status = get_status_with_retry(machine.get()).status();
  const auto tool1 = entries(status, 1);
  live_require(status.io().tool().tool_in_spindle() == 0 && tool1.size() == 1,
               "LinuxCNC starts with tool 1 in the table, not in the spindle");
  live_require(status.tool_table_generation() != before,
               "a restart does not bring back an earlier generation");
  live_require(
      apply(machine.get(), put_request(before, put_tool(1, -1.0, "stale")))
              .status.error_code() == grpc::StatusCode::ABORTED,
      "changes made before the restart are refused");

  ApplyToolChangesRequest remove;
  remove.set_expected_generation(status.tool_table_generation());
  remove.add_changes()->mutable_delete_tool()->set_tool_no(1);
  const auto removed = apply(machine.get(), remove);
  require_applied(removed, "the tool loaded before the restart can be deleted");
  require_applied(
      apply(machine.get(),
            put_request(removed.response.generation(), put_from(tool1[0]))),
      "tool 1 is put back");
  std::cout << "LIVE_TOOL_RESTART_READY\n";
  return 0;
}

}  // namespace grpc_live

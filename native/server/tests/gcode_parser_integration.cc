#include <unistd.h>

#include <algorithm>
#include <cassert>
#include <cmath>
#include <cstddef>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <iterator>
#include <stdexcept>
#include <string>
#include <vector>

#include "linuxcnc_grpc/gcode/parser.hpp"
#include "linuxcnc_grpc/linuxcnc/active_ini.hpp"
#include "linuxcnc_grpc/linuxcnc/pocket_offsets.hpp"

using linuxcnc::server::ActiveIni;
using linuxcnc::server::PocketOffset;
using linuxcnc::server::read_pocket_offsets;

using linuxcnc::server::gcode::ArcOp;
using linuxcnc::server::gcode::CutterCompensationChangeOp;
using linuxcnc::server::gcode::CutterCompensationMode;
using linuxcnc::server::gcode::DwellOp;
using linuxcnc::server::gcode::FeedOp;
using linuxcnc::server::gcode::FeedRateChangeOp;
using linuxcnc::server::gcode::G5xOffsetOp;
using linuxcnc::server::gcode::G92OffsetOp;
using linuxcnc::server::gcode::Operation;
using linuxcnc::server::gcode::OperationBatch;
using linuxcnc::server::gcode::ParseError;
using linuxcnc::server::gcode::ParseOptions;
using linuxcnc::server::gcode::PlaneChangeOp;
using linuxcnc::server::gcode::SerializedRs274Parser;
using linuxcnc::server::gcode::TraverseOp;
using linuxcnc::server::gcode::UnitsChangeOp;

namespace {

template <typename T>
std::size_t count_operations(const std::vector<Operation>& operations) {
  return static_cast<std::size_t>(std::count_if(
      operations.begin(), operations.end(),
      [](const auto& op) { return std::holds_alternative<T>(op); }));
}

bool nearly_equal(double actual, double expected) {
  return std::abs(actual - expected) < 1e-9;
}

}  // namespace

int main(int argc, char** argv) {
  if (argc != 14) {
    std::cerr << "usage: gcode_parser_integration <ini-path> <gcode-path> "
                 "<operations-gcode-path> <cutter-comp-gcode-path> "
                 "<python-remap-gcode-path> <modal-free-metric-path> "
                 "<missing-linear-units-ini> <xyzau-ini> "
                 "<rotary-axis-gcode-path> <unknown-start-gcode-path> "
                 "<reads-start-position-gcode-path> "
                 "<arc-unknown-start-gcode-path> <invalid-pocket-ini>\n";
    return 2;
  }

  std::size_t delivered = 0;
  std::size_t operations = 0;
  SerializedRs274Parser parser;
  ParseOptions options;
  options.ini_path = argv[1];
  options.batch_size = 2;
  options.on_batch = [&](OperationBatch&& batch) {
    assert(!batch.empty());
    assert(batch.size() <= options.batch_size);
    operations += batch.size();
    ++delivered;
  };

  const auto parsed = parser.parse_file(argv[2], options);
  assert(!parsed.cancelled);
  assert(parsed.operationCount == operations);
  assert(parsed.operationCount > 0);
  assert(delivered > 0);
  assert(parsed.extents.isValid());

  std::vector<Operation> preview_operations;
  ParseOptions preview_options;
  preview_options.ini_path = argv[1];
  preview_options.batch_size = 3;
  preview_options.on_batch = [&](OperationBatch&& batch) {
    preview_operations.insert(preview_operations.end(),
                              std::make_move_iterator(batch.begin()),
                              std::make_move_iterator(batch.end()));
  };
  const auto preview = parser.parse_file(argv[3], preview_options);
  assert(!preview.cancelled);
  assert(preview.operationCount == preview_operations.size());
  assert(count_operations<TraverseOp>(preview_operations) >= 2);
  assert(count_operations<FeedOp>(preview_operations) >= 3);
  assert(count_operations<ArcOp>(preview_operations) == 2);
  assert(count_operations<DwellOp>(preview_operations) == 1);
  assert(count_operations<G5xOffsetOp>(preview_operations) >= 1);
  assert(count_operations<G92OffsetOp>(preview_operations) >= 1);
  assert(count_operations<PlaneChangeOp>(preview_operations) >= 2);
  // Interpreter initialization may report its configured unit system before
  // the program's explicit G21. The G20/G21 pair must add at least two unit
  // transitions in every case.
  assert(count_operations<UnitsChangeOp>(preview_operations) >= 2);
  assert(count_operations<FeedRateChangeOp>(preview_operations) >= 2);
  assert(preview.extents.isValid());
  assert(preview.extents.max.x >= 25.4);
  assert(preview.extents.max.y >= 50.8);

  const auto inch_feed = std::find_if(
      preview_operations.begin(), preview_operations.end(), [](const auto& op) {
        const auto* feed = std::get_if<FeedOp>(&op);
        return feed && nearly_equal(feed->pos.x, 25.4) &&
               nearly_equal(feed->pos.y, 50.8);
      });
  assert(inch_feed != preview_operations.end());

  // Cutter compensation is resolved by the interpreter before canonical
  // output. The preview therefore receives the compensated tool-center path:
  // a 2 mm diameter left compensation offsets these legs by a 1 mm radius.
  std::vector<Operation> compensated_operations;
  ParseOptions compensated_options;
  compensated_options.ini_path = argv[1];
  compensated_options.on_batch = [&](OperationBatch&& batch) {
    compensated_operations.insert(compensated_operations.end(),
                                  std::make_move_iterator(batch.begin()),
                                  std::make_move_iterator(batch.end()));
  };
  const auto compensated = parser.parse_file(argv[4], compensated_options);
  assert(!compensated.cancelled);
  assert(compensated.operationCount == compensated_operations.size());
  const auto compensated_horizontal =
      std::find_if(compensated_operations.begin(), compensated_operations.end(),
                   [](const auto& op) {
                     const auto* feed = std::get_if<FeedOp>(&op);
                     return feed && nearly_equal(feed->pos.x, 9.0) &&
                            nearly_equal(feed->pos.y, 1.0);
                   });
  const auto compensated_vertical =
      std::find_if(compensated_operations.begin(), compensated_operations.end(),
                   [](const auto& op) {
                     const auto* feed = std::get_if<FeedOp>(&op);
                     return feed && nearly_equal(feed->pos.x, 9.0) &&
                            nearly_equal(feed->pos.y, 10.0);
                   });
  assert(compensated_horizontal != compensated_operations.end());
  assert(compensated_vertical != compensated_operations.end());
  const auto compensation_on = std::find_if(
      compensated_operations.begin(), compensated_operations.end(),
      [](const auto& op) {
        const auto* change = std::get_if<CutterCompensationChangeOp>(&op);
        return change && change->mode == CutterCompensationMode::LEFT;
      });
  const auto compensation_off = std::find_if(
      compensation_on, compensated_operations.end(), [](const auto& op) {
        const auto* change = std::get_if<CutterCompensationChangeOp>(&op);
        return change && change->mode == CutterCompensationMode::OFF;
      });
  assert(compensation_on != compensated_operations.end());
  assert(compensation_on < compensated_horizontal);
  assert(compensated_vertical < compensation_off);
  assert(compensation_off != compensated_operations.end());
  const auto compensation_right = std::find_if(
      compensation_off, compensated_operations.end(), [](const auto& op) {
        const auto* change = std::get_if<CutterCompensationChangeOp>(&op);
        return change && change->mode == CutterCompensationMode::RIGHT;
      });
  const auto final_compensation_off = std::find_if(
      compensation_right, compensated_operations.end(), [](const auto& op) {
        const auto* change = std::get_if<CutterCompensationChangeOp>(&op);
        return change && change->mode == CutterCompensationMode::OFF;
      });
  assert(compensation_right != compensated_operations.end());
  assert(final_compensation_off != compensated_operations.end());

  // Both self.execute() and direct emccanon calls in a Python remap use the
  // same recording canon as ordinary G-code. No callback into the RPC adapter
  // is involved, and self.task == 0 keeps LinuxCNC's preview semantics.
  std::vector<Operation> remap_operations;
  ParseOptions remap_options;
  remap_options.ini_path = argv[1];
  remap_options.on_batch = [&](OperationBatch&& batch) {
    remap_operations.insert(remap_operations.end(),
                            std::make_move_iterator(batch.begin()),
                            std::make_move_iterator(batch.end()));
  };
  const auto remapped = parser.parse_file(argv[5], remap_options);
  assert(!remapped.cancelled);
  assert(remapped.operationCount == remap_operations.size());
  const auto self_execute_feed = std::find_if(
      remap_operations.begin(), remap_operations.end(), [](const auto& op) {
        const auto* feed = std::get_if<FeedOp>(&op);
        return feed && nearly_equal(feed->pos.x, 12.0) &&
               nearly_equal(feed->pos.y, 3.0);
      });
  const auto direct_canon_feed = std::find_if(
      remap_operations.begin(), remap_operations.end(), [](const auto& op) {
        const auto* feed = std::get_if<FeedOp>(&op);
        return feed && feed->lineNumber == 405 &&
               nearly_equal(feed->pos.x, 20.0) &&
               nearly_equal(feed->pos.y, 4.0);
      });
  assert(self_execute_feed != remap_operations.end());
  assert(direct_canon_feed != remap_operations.end());

  std::vector<Operation> modal_free_operations;
  ParseOptions modal_free_options;
  modal_free_options.ini_path = argv[1];
  modal_free_options.on_batch = [&](OperationBatch&& batch) {
    modal_free_operations.insert(modal_free_operations.end(),
                                 std::make_move_iterator(batch.begin()),
                                 std::make_move_iterator(batch.end()));
  };
  parser.parse_file(argv[6], modal_free_options);
  const auto metric_move =
      std::find_if(modal_free_operations.begin(), modal_free_operations.end(),
                   [](const auto& op) {
                     const auto* traverse = std::get_if<TraverseOp>(&op);
                     return traverse && nearly_equal(traverse->pos.x, 1.0);
                   });
  assert(metric_move != modal_free_operations.end());

  // Preserve the pre-refactor policy: an INI without LINEAR_UNITS starts the
  // preview canon in inches. A modal-free X1 move therefore lands at 25.4 mm.
  std::vector<Operation> default_unit_operations;
  ParseOptions default_unit_options;
  default_unit_options.ini_path = argv[7];
  default_unit_options.on_batch = [&](OperationBatch&& batch) {
    default_unit_operations.insert(default_unit_operations.end(),
                                   std::make_move_iterator(batch.begin()),
                                   std::make_move_iterator(batch.end()));
  };
  parser.parse_file(argv[6], default_unit_options);
  const auto default_inch_move =
      std::find_if(default_unit_operations.begin(),
                   default_unit_operations.end(), [](const auto& op) {
                     const auto* traverse = std::get_if<TraverseOp>(&op);
                     return traverse && nearly_equal(traverse->pos.x, 25.4);
                   });
  assert(default_inch_move != default_unit_operations.end());

  // The preview accepts exactly the axes [TRAJ]COORDINATES configures, as task
  // does: an A and U move parses with X Y Z A U and is refused with X Y Z.
  std::vector<Operation> rotary_operations;
  ParseOptions rotary_options;
  rotary_options.ini_path = argv[8];
  rotary_options.on_batch = [&](OperationBatch&& batch) {
    rotary_operations.insert(rotary_operations.end(),
                             std::make_move_iterator(batch.begin()),
                             std::make_move_iterator(batch.end()));
  };
  parser.parse_file(argv[9], rotary_options);
  const auto rotary_move = std::find_if(
      rotary_operations.begin(), rotary_operations.end(), [](const auto& op) {
        const auto* traverse = std::get_if<TraverseOp>(&op);
        return traverse && nearly_equal(traverse->pos.x, 1.0) &&
               nearly_equal(traverse->pos.a, 90.0) &&
               nearly_equal(traverse->pos.u, 2.0);
      });
  assert(rotary_move != rotary_operations.end());

  bool unconfigured_axis_refused = false;
  ParseOptions xyz_options;
  xyz_options.ini_path = argv[1];
  try {
    parser.parse_file(argv[9], xyz_options);
  } catch (const ParseError& error) {
    unconfigured_axis_refused =
        std::string(error.what()).find("Bad character 'a'") !=
        std::string::npos;
  }
  assert(unconfigured_axis_refused);

  // The machine's position when the program starts is unknown, so an axis
  // stays unknown (NaN) until a motion gives it a position. G30 Z7 first
  // moves to Z7, keeping X and Y where they are, then moves Z to the stored
  // G30 position (0 in the fixture parameters).
  std::vector<TraverseOp> unknown_start_traverses;
  ParseOptions unknown_start_options;
  unknown_start_options.ini_path = argv[1];
  unknown_start_options.batch_size = 1;
  unknown_start_options.on_batch = [&](OperationBatch&& batch) {
    for (const auto& op : batch)
      if (const auto* traverse = std::get_if<TraverseOp>(&op))
        unknown_start_traverses.push_back(*traverse);
  };
  const auto unknown_start = parser.parse_file(argv[10], unknown_start_options);
  assert(unknown_start_traverses.size() == 4);
  const auto& first_move = unknown_start_traverses[0].pos;
  assert(nearly_equal(first_move.x, 5.0));
  assert(std::isnan(first_move.y) && std::isnan(first_move.z));
  const auto& g30_intermediate = unknown_start_traverses[1].pos;
  assert(nearly_equal(g30_intermediate.x, 5.0));
  assert(std::isnan(g30_intermediate.y));
  assert(nearly_equal(g30_intermediate.z, 7.0));
  const auto& g30_stored = unknown_start_traverses[2].pos;
  assert(std::isnan(g30_stored.y) && nearly_equal(g30_stored.z, 0.0));
  const auto& known = unknown_start_traverses[3].pos;
  assert(nearly_equal(known.x, 5.0) && nearly_equal(known.y, 6.0) &&
         nearly_equal(known.z, 0.0));
  // Extents cover known positions only, not an invented start.
  assert(nearly_equal(unknown_start.extents.min.x, 5.0));
  assert(nearly_equal(unknown_start.extents.max.x, 5.0));
  assert(nearly_equal(unknown_start.extents.min.y, 6.0));
  assert(nearly_equal(unknown_start.extents.min.z, 0.0));
  assert(nearly_equal(unknown_start.extents.max.z, 7.0));

  // LinuxCNC cannot interpret a program that reads the position while it is
  // unknown. Such a program is previewed from the origin instead of failing.
  std::vector<Operation> reads_start_operations;
  ParseOptions reads_start_options;
  reads_start_options.ini_path = argv[1];
  reads_start_options.on_batch = [&](OperationBatch&& batch) {
    reads_start_operations.insert(reads_start_operations.end(),
                                  std::make_move_iterator(batch.begin()),
                                  std::make_move_iterator(batch.end()));
  };
  const auto reads_start = parser.parse_file(argv[11], reads_start_options);
  assert(reads_start.operationCount == reads_start_operations.size());
  assert(count_operations<TraverseOp>(reads_start_operations) == 1);
  const auto from_origin =
      std::find_if(reads_start_operations.begin(), reads_start_operations.end(),
                   [](const auto& op) {
                     const auto* traverse = std::get_if<TraverseOp>(&op);
                     return traverse && nearly_equal(traverse->pos.x, 1.0) &&
                            nearly_equal(traverse->pos.y, 0.0) &&
                            nearly_equal(traverse->pos.z, 0.0);
                   });
  assert(from_origin != reads_start_operations.end());

  // An arc before the position is known would have an unknown centre, but
  // only positions may be unknown. Such a program is also previewed from the
  // origin.
  std::vector<Operation> arc_start_operations;
  ParseOptions arc_start_options;
  arc_start_options.ini_path = argv[1];
  arc_start_options.on_batch = [&](OperationBatch&& batch) {
    arc_start_operations.insert(arc_start_operations.end(),
                                std::make_move_iterator(batch.begin()),
                                std::make_move_iterator(batch.end()));
  };
  const auto arc_start = parser.parse_file(argv[12], arc_start_options);
  assert(arc_start.operationCount == arc_start_operations.size());
  assert(count_operations<ArcOp>(arc_start_operations) == 1);
  const auto arc_from_origin = std::find_if(
      arc_start_operations.begin(), arc_start_operations.end(),
      [](const auto& op) { return std::holds_alternative<ArcOp>(op); });
  const auto& arc = std::get<ArcOp>(*arc_from_origin);
  assert(nearly_equal(arc.arcData.centerFirst, 5.0));
  assert(nearly_equal(arc.arcData.centerSecond, 0.0));
  assert(nearly_equal(arc.arcData.axisEndPoint, 0.0));
  assert(nearly_equal(arc.pos.x, 10.0) && nearly_equal(arc.pos.y, 0.0) &&
         nearly_equal(arc.pos.z, 0.0));

  // A callback can cancel after a bounded batch. Cancellation is observed
  // before the next rs274 read/execute step and never removes that batch.
  std::size_t cancelled_batches = 0;
  std::stop_source stop_source;
  ParseOptions cancelled_options;
  cancelled_options.ini_path = argv[1];
  cancelled_options.batch_size = 1;
  cancelled_options.on_batch = [&](OperationBatch&& batch) {
    assert(batch.size() == 1);
    ++cancelled_batches;
    stop_source.request_stop();
  };
  cancelled_options.stop_token = stop_source.get_token();
  const auto cancelled = parser.parse_file(argv[2], cancelled_options);
  assert(cancelled.cancelled);
  // A single interpreter execute step may emit more than one canonical
  // operation; cancellation is intentionally checked at the step boundary.
  assert(cancelled_batches >= 1);
  assert(cancelled.operationCount >= 1);

  // The preview reads the pocket offsets task's interpreter reads, from the
  // same INI file: one task refuses at startup is refused here too, with the
  // reason, and the next parse of a usable INI works again.
  std::string pocket_refusal;
  ParseOptions invalid_pocket_options;
  invalid_pocket_options.ini_path = argv[13];
  try {
    parser.parse_file(argv[2], invalid_pocket_options);
  } catch (const std::runtime_error& error) {
    pocket_refusal = error.what();
  }
  assert(pocket_refusal.find("[POCKET_3]: not a pocket") != std::string::npos);
  ParseOptions recovered_options;
  recovered_options.ini_path = argv[1];
  assert(parser.parse_file(argv[2], recovered_options).operationCount > 0);

  // The server publishes the pocket offsets through the interpreter's own
  // reader: an INI the preview refuses is refused with the same reason, one
  // without [POCKET_<n>] sections has none, and entry 0 is pocket 1 with a
  // pocket without a section at zero.
  std::string published_refusal;
  try {
    (void)read_pocket_offsets(ActiveIni(argv[13]));
  } catch (const std::runtime_error& error) {
    published_refusal = error.what();
  }
  assert(published_refusal.find("[POCKET_3]: not a pocket") !=
         std::string::npos);
  assert(read_pocket_offsets(ActiveIni(argv[1])).empty());
  const auto turret_ini =
      std::filesystem::temp_directory_path() /
      ("linuxcnc-pocket-offsets-" + std::to_string(::getpid()) + ".ini");
  std::ofstream(turret_ini) << "[EMCIO]\nPOCKETS = 3\n"
                               "[POCKET_1]\nX_OFFSET = 10\nZ_OFFSET = -30.5\n"
                               "[POCKET_3]\nZ_OFFSET = 7.5\nW_OFFSET = 2\n";
  const auto offsets = read_pocket_offsets(ActiveIni(turret_ini));
  std::filesystem::remove(turret_ini);
  assert((offsets == std::vector<PocketOffset>{{10, 0, -30.5, 0, 0, 0, 0, 0, 0},
                                               {0, 0, 0, 0, 0, 0, 0, 0, 0},
                                               {0, 0, 7.5, 0, 0, 0, 0, 0, 2}}));
  return 0;
}

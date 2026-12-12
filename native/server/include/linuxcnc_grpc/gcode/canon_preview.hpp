// Adapter from LinuxCNC recording-canon events to native preview operations.

#ifndef LINUXCNC_GRPC_GCODE_CANON_PREVIEW_HPP
#define LINUXCNC_GRPC_GCODE_CANON_PREVIEW_HPP

#include <functional>
#include <stdexcept>
#include <stop_token>

#include "linuxcnc_grpc/gcode/operation_types.hpp"

namespace linuxcnc::recording {
class Session;
}

namespace linuxcnc::server::gcode {

// Thrown when a value other than a position derives from the unknown start
// position: an arc centre or helix end point, a NURBS control point, or an
// inverse-time (G93) feed rate. Only positions may be unknown.
// The parser then previews the program from a known start instead.
class UnknownStartError : public std::runtime_error {
 public:
  UnknownStartError()
      : std::runtime_error("G-code preview needs a known start position") {}
};

/** Context for translating one recording-canon event stream. */
struct ParseContext {
  // Output
  std::vector<Operation> operations;
  Extents extents;

  // Current state
  Position currentPosition;
  Plane currentPlane = Plane::XY;
  Units currentUnits = Units::MM;
  double currentFeedRate = 0.0;
  int selectedTool = 0;
  // Canon callbacks use the active program units; operations are normalized
  // to millimetres at this boundary.
  double linearUnitScale = 25.4;

  // For tracking state changes
  double lastFeedRate = -1.0;

  // Progress callback
  std::function<void(const ParseProgress&)> progressCallback;
  std::function<void(OperationBatch&&)> batchCallback;
  std::stop_token stopToken;
  std::size_t batchSize = 128;
  std::size_t operationCount = 0;
  size_t totalBytes = 0;
  size_t linesProcessed = 0;

  // Helper methods
  void addOperation(Operation&& op);
  void flushReadyBatch();
  void flushBatch();
  void updateExtents(const Position& pos);
  void reportProgress(size_t bytesRead);
};

// Starts the translation where the recording canon starts, including the axes
// whose start position is unknown.
void beginRecording(const ::linuxcnc::recording::Session& session,
                    ParseContext& context);

void consumeRecordingEvents(::linuxcnc::recording::Session& session,
                            ParseContext& context);

}  // namespace linuxcnc::server::gcode

#endif  // LINUXCNC_GRPC_GCODE_CANON_PREVIEW_HPP

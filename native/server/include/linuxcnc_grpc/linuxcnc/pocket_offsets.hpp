#pragma once
#include <array>
#include <vector>

namespace linuxcnc::server {
class ActiveIni;

// The offset of one pocket on X, Y, Z, A, B, C, U, V and W, in machine units.
using PocketOffset = std::array<double, 9>;

// The pocket offsets of a fixed-pocket tool changer as LinuxCNC applies them:
// read with LinuxCNC's own reader, the one its interpreter uses. Entry 0 is
// pocket 1 and the last is pocket [EMCIO]POCKETS; a pocket without a
// [POCKET_<n>] section is zero. Empty when the INI file sets no pocket
// offsets. Throws std::runtime_error with LinuxCNC's reason for a
// configuration LinuxCNC refuses to start with.
std::vector<PocketOffset> read_pocket_offsets(const ActiveIni& ini);
}  // namespace linuxcnc::server

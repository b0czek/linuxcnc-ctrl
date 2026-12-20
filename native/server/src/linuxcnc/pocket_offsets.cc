#include "linuxcnc_grpc/linuxcnc/pocket_offsets.hpp"

#include <stdexcept>
#include <string>

#include "inifile.hh"
#include "linuxcnc_grpc/linuxcnc/active_ini.hpp"
#include "pocket_offsets.hh"

namespace linuxcnc::server {
std::vector<PocketOffset> read_pocket_offsets(const ActiveIni& ini) {
  const bool random_toolchanger =
      ini.file().findBoolV("RANDOM_TOOLCHANGER", "EMCIO", false);
  std::vector<EmcPose> pockets;
  std::string error;
  if (::read_pocket_offsets(ini.file(), random_toolchanger, &pockets, &error) !=
      0)
    throw std::runtime_error(error);
  std::vector<PocketOffset> offsets;
  // LinuxCNC's entry 0 stands for "no pocket" and is always zero.
  for (std::size_t pocket = 1; pocket < pockets.size(); ++pocket) {
    const auto& p = pockets[pocket];
    offsets.push_back(
        {p.tran.x, p.tran.y, p.tran.z, p.a, p.b, p.c, p.u, p.v, p.w});
  }
  return offsets;
}
}  // namespace linuxcnc::server

#include <cassert>
#include <iostream>
#include <string>

#include "linuxcnc_grpc/hal/commands.hpp"

using linuxcnc::server::kMaxHalCommandLength;
using linuxcnc::server::reject_hal_command;

namespace {

void accepted(const std::string& line) {
  if (const auto reason = reject_hal_command(line)) {
    std::cerr << "expected '" << line << "' to be accepted: " << *reason
              << '\n';
    assert(false);
  }
}

void rejected(const std::string& line) {
  if (!reject_hal_command(line)) {
    std::cerr << "expected '" << line << "' to be rejected\n";
    assert(false);
  }
}

}  // namespace

int main() {
  // The wiring and component commands, written as in a HAL file.
  accepted("net spindle-on spindle.0.on => hm2_7i96s.0.ssr.00.out-00");
  accepted(
      "  net estop-loop iocontrol.0.user-enable-out "
      "iocontrol.0.emc-enable-in # loop back");
  accepted("linkpp and2.0.out or2.0.in0");
  accepted("linkps and2.0.out estop");
  accepted("linksp estop and2.0.in0");
  accepted("unlinkp and2.0.in0");
  accepted("newsig cycle-start bit");
  accepted("delsig cycle-start");
  accepted("setp pid.x.Pgain [JOINT_0]P");
  accepted("sets spindle-at-speed 1");
  accepted("loadrt and2 names=hand-off.and,hand-off.ready");
  accepted("loadrt debounce cfg=2");
  accepted("unloadrt and2");
  accepted("addf hand-off.and servo-thread");
  accepted("delf hand-off.and servo-thread");
  accepted("\tsetp\tpid.x.Igain 0");

  // Every other halcmd command: programs, files, shells and listings.
  rejected("loadusr -W hal_manualtoolchange");
  rejected("source other.hal");
  rejected("save all /tmp/out.hal");
  rejected("show pin");
  rejected("lock all");
  rejected("start");
  rejected("waitusr hal_manualtoolchange");
  rejected("quit");

  // A command word halcmd could rewrite by quoting or substitution.
  rejected("$COMMAND -W hal_manualtoolchange");
  rejected("[HAL]COMMAND hal_manualtoolchange");
  rejected("\"loadusr\" -W hal_manualtoolchange");
  rejected("'net' a b");
  rejected("lo\"adusr\" -W hal_manualtoolchange");
  rejected("net# a b");
  // halcmd looks commands up case-sensitively.
  rejected("NET a b");
  // halcmd's "pin = value" form names no command.
  rejected("and2.0.in0 = 1");

  // One line is one command.
  rejected("setp a 1\nloadusr -W hal_manualtoolchange");
  rejected("setp a 1\rloadusr -W hal_manualtoolchange");
  rejected(std::string("setp a 1\0loadusr x", 18));
  rejected("net a b \\");
  rejected("");
  rejected("   ");
  rejected("# only a comment");
  rejected("setp a " + std::string(kMaxHalCommandLength, '1'));

  // A module is named, never given by path or substitution.
  rejected("loadrt ../../tmp/module");
  rejected("loadrt /usr/lib/linuxcnc/modules/and2");
  rejected("loadrt $MODULE");
  rejected("loadrt [HAL]MODULE");
  rejected("loadrt \"and2\"");
  rejected("loadrt");
  rejected("unloadrt ../and2");
  return 0;
}

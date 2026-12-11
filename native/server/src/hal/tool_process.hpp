#pragma once

#include <sys/types.h>

#include <string>
#include <vector>

namespace linuxcnc::server {

// LinuxCNC's halcmd.
extern const char* const kHalcmdPath;

// Starts a LinuxCNC HAL tool such as halcmd, as LinuxCNC's displays start one.
// The daemon blocks its shutdown signals in every thread; the child starts
// with LinuxCNC's ordinary signal handling. It leads its own process group, so
// a terminal's interrupt meant for the daemon does not reach it and the caller
// can end it with everything it starts by signalling the group. It inherits no
// descriptor above standard error, so listener and session sockets do not
// outlive the daemon in it. When `input` or `output` is not -1, it becomes
// the child's standard input, or its standard output and error.
//
// Returns 0 and sets `*child`, or an errno value.
int spawn_hal_tool(const std::vector<std::string>& arguments, pid_t* child,
                   int input = -1, int output = -1);

}  // namespace linuxcnc::server

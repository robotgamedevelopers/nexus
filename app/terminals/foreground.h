// The process in the foreground of a terminal, for its label (remote_label.h): v1.0.80's src/foreground.h, carried for
// macOS (sysctl) and Linux (/proc). Small system calls.
#pragma once

#include <string>
#include <string_view>
#include <vector>

namespace nexus::app::terminals {

// The foreground process group on the terminal of the process `shell`, by its leader's process id: the shell itself at
// its prompt, or the job it runs. -1 if the shell has exited or the system cannot tell.
int foreground_group(int shell);
// The arguments of the process `leader`, argv[0] first, when argv[0]'s file name is `program`; empty for any other
// program, whose arguments may hold what is nobody's here, or if it is gone or the system will not say. What was read of
// it on the way is overwritten.
std::vector<std::string> arguments_of(int leader, std::string_view program);

// The directory the process `leader` works in; empty if it is gone or the system will not say.
std::string directory_of(int leader);
// The path in `url`, a program's word for its directory (OSC 7): of a file URL that names this machine, `host`, or none.
// Empty for any other: a shell beyond an ssh speaks of a directory that is not here. Pure.
std::string path_of_url(std::string_view url, std::string_view host);

// The terminal's foreground group in /proc/<pid>/stat's line (tpgid, the eighth field, read after the last ")", since the
// command name between parentheses may hold spaces and parentheses): -1 for no terminal, or no stat line. Pure.
int terminal_group_of_stat(std::string_view stat);
// The arguments in /proc/<pid>/cmdline's bytes, each ended by a NUL (the last one's may be missing). Pure.
std::vector<std::string> arguments_of_cmdline(std::string_view cmdline);

}  // namespace nexus::app::terminals

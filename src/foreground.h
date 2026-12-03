// Foreground process information for terminal tab labels.
//
// macOS reads it with sysctl, Linux from /proc, and Windows from WSL2's /proc through one helper process
// (wsl_foreground.h), since a Windows terminal tab's shell is a bash inside WSL2: there the numbers are Linux's process
// ids inside WSL2, and the shell is known by the number of its mark (terminal_launch.h, wslShellMark) rather than by a
// Windows process id.

#pragma once

#include <string>
#include <string_view>
#include <vector>

namespace nexus {

// The arguments (argv[0] first) of the leader of the foreground process group on the terminal of `shell`: the shell
// itself at its prompt, or the job it runs. Empty if the shell has exited or the system cannot tell.
std::vector<std::string> foregroundArguments(int shell);

// The two halves of foregroundArguments: the foreground process group on the terminal of `shell`, by its leader's
// process id (-1 if the shell has exited or the system cannot tell), one small system call (on Windows, one round trip
// to the helper inside WSL2, at most WslForeground::kReplySeconds); and the arguments of the process `leader`, a copy of
// up to the system's argument limit.
//
// `shell` is the shell's process id on macOS and Linux; on Windows it is the number its mark was made with
// (wslShellMark(GetCurrentProcessId(), shell)), and `leader` a process id inside WSL2.
int foregroundGroup(int shell);
std::vector<std::string> processArguments(int leader);

// The mark that terminal_launch.h puts on a WSL2 shell so that foregroundGroup(shell) finds it: wslShellMark of this
// process's id and `shell` on Windows; empty on macOS and Linux, whose shells are known by their process ids.
std::string terminalMark(int shell);

// The foreground process group of the terminal of the process whose /proc/<pid>/stat is `stat` (its tpgid, the eighth
// field, read after the last ")" since the command name between parentheses may hold spaces and parentheses): -1 if it
// has no terminal or the line is not a stat line. Pure.
int terminalGroupOfStat(std::string_view stat);

// The arguments in /proc/<pid>/cmdline's bytes `cmdline`: each ended by a NUL (the last one's NUL may be missing). Empty
// for none (a kernel thread, or a process that has exited). Pure.
std::vector<std::string> argumentsOfCmdline(std::string_view cmdline);

} // namespace nexus

// nexus embed, part B: the wall's plans, built as data by pure functions (no system calls), so the unit tests read
// every rule. spawn_posix.cpp applies them.
#pragma once

#include "embed_wall.h"

#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

namespace nexus::app::embed_wall::plan {

// Real (symlink-free) absolute paths, checked by the caller.
struct Paths {
    std::string binary;
    std::string install_dir;
    std::string session_dir;
};

// Why a path cannot be carried into a plan ("" when it can): not absolute, holds '..', a quote, a backslash, a
// control byte, or is "/".
std::string bad_path(const std::string& p);

bool under(const std::string& path, const std::string& dir);

// ---- macOS: a sandbox-exec profile ----
//
// Paths go in as -D parameters (never spliced into the text); ports are numbers. The profile denies by default,
// imports Apple's system.sb (the frameworks, dyld and /usr/lib a program needs to load), and then allows only:
// exec of BINARY, reads (and executable maps) of INSTALL, reads and writes of SESSION, and TCP to localhost on the
// proxy and MCP ports. Keychain and security agent lookups are denied after the import.
struct DarwinPlan {
    std::string profile;
    std::vector<std::string> params;  // NAME=value for -D
    std::vector<std::string> argv;    // /usr/bin/sandbox-exec -D ... -p <profile> <binary> <args...>
};

// allow_fork: only for a harness that needs to fork (agy). claude 2.1.341 and codex 0.153.4 start and pass part A's
// game-only check with process-fork denied, so their profiles deny it: the walled tree is the CLI alone, and libnexus's
// stop has no forked process to miss (app/embed/src/proc_tree.h).
DarwinPlan darwin_plan(const Paths& p, std::uint16_t proxy_port, std::uint16_t mcp_port,
                       const std::vector<std::string>& args_after_binary, bool allow_fork = false);

// ---- Linux: Landlock rules and a seccomp program ----

namespace ll {
inline constexpr std::uint64_t kExecute = 1ull << 0;
inline constexpr std::uint64_t kWriteFile = 1ull << 1;
inline constexpr std::uint64_t kReadFile = 1ull << 2;
inline constexpr std::uint64_t kReadDir = 1ull << 3;
inline constexpr std::uint64_t kRemoveDir = 1ull << 4;
inline constexpr std::uint64_t kRemoveFile = 1ull << 5;
inline constexpr std::uint64_t kMakeChar = 1ull << 6;
inline constexpr std::uint64_t kMakeDir = 1ull << 7;
inline constexpr std::uint64_t kMakeReg = 1ull << 8;
inline constexpr std::uint64_t kMakeSock = 1ull << 9;
inline constexpr std::uint64_t kMakeFifo = 1ull << 10;
inline constexpr std::uint64_t kMakeBlock = 1ull << 11;
inline constexpr std::uint64_t kMakeSym = 1ull << 12;
inline constexpr std::uint64_t kRefer = 1ull << 13;     // ABI 2
inline constexpr std::uint64_t kTruncate = 1ull << 14;  // ABI 3
inline constexpr std::uint64_t kIoctlDev = 1ull << 15;  // ABI 5
inline constexpr std::uint64_t kNetBindTcp = 1ull << 0;
inline constexpr std::uint64_t kNetConnectTcp = 1ull << 1;
inline constexpr std::uint64_t kScopeAbstractUnix = 1ull << 0;  // ABI 6
inline constexpr std::uint64_t kScopeSignal = 1ull << 1;        // ABI 6
}  // namespace ll

struct Rule {
    std::string path;
    std::uint64_t access = 0;
    bool must = false;  // refuse to start if it cannot be added (the install and the session); others are skipped
};

struct Insn {
    std::uint16_t code = 0;
    std::uint8_t jt = 0;
    std::uint8_t jf = 0;
    std::uint32_t k = 0;
};

struct LinuxPlan {
    int abi = 0;
    std::uint64_t handled_fs = 0;
    std::uint64_t handled_net = 0;
    std::uint64_t scoped = 0;
    std::vector<Rule> rules;
    std::vector<std::uint16_t> connect_ports;
    std::vector<Insn> seccomp;
    std::vector<std::string> seccomp_lines;  // what the program does, one line each
    // The two instructions whose k is the launcher's execve pointer (low and high words); patch_exec_pointer fills them.
    std::size_t exec_lo = 0;
    std::size_t exec_hi = 0;
    std::uint32_t connect_nr = 0;
};

// The OS runtime a dynamically linked program needs, read-only, that exist on this host: given by the caller (the
// spawner lists them from the real filesystem) so the plan stays pure. `interp` is the ELF interpreter (PT_INTERP),
// which gets execute as well as read, or "" for a static binary.
struct LinuxRuntime {
    std::vector<std::string> read_dirs;
    std::vector<std::string> read_files;
    std::vector<std::string> rw_files;  // /dev/null and the like
    std::string interp;
    std::string proc_self;  // "/proc/self" (the child's own /proc entry), or "" to leave /proc out
};

// The default candidate list (the spawner keeps those that exist).
LinuxRuntime default_linux_runtime_candidates();

Status linux_plan(const Paths& p, std::uint16_t proxy_port, std::uint16_t mcp_port, const WallHost& host,
                  const LinuxRuntime& rt, LinuxPlan& out);

void patch_exec_pointer(LinuxPlan& plan, std::uint64_t pointer);

// ---- Linux: the connect gate's decision over the caller's sockaddr bytes (as copied from its memory) ----
struct GateDecision {
    bool allow = false;
    std::string reason;  // for a refusal: what was asked, by family, address and port
};

GateDecision gate_decide(const std::uint8_t* sockaddr_bytes, std::size_t len, const std::vector<std::uint16_t>& ports);

}  // namespace nexus::app::embed_wall::plan

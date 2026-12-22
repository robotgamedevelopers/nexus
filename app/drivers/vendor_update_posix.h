// The real file ports of a vendor update (vendor_update.h Ports), as v1.0.80's src/server/harness_update_posix.cpp
// (the specification: read, never compiled), to v2's stricter contract: the links a program resolves through in
// realpath's order, realpath, a link switched in one rename, a copy kept to go back to written under a temporary name
// and renamed once whole (a leftover temporary from a stop is replaced, never taken), a kept copy put back by copying
// it beside and renaming it over (the kept copy stays until prune), and pruning. Each is safe to stop at any point.
//
// A copy is a clone where the filesystem makes one (macOS clonefile), else, inside a directory, each file hard-linked
// (an updater that installs beside writes a new version and leaves the old files as they are), else, and always for a
// file kept on its own (one updated in place would change a hard link with it), its bytes copied. Every copy is
// fsynced before its rename, and the directory it is renamed in after.
//
// run and canary are left unset: the server wires them to the walled runner and the sessions' no-provider check.
// POSIX (Linux, macOS, FreeBSD). On Windows every port refuses (no harness is updated there yet).

#pragma once

#include "vendor_update.h"

#include <string>
#include <string_view>

namespace nexus::app::drivers::vendor_update {

// The temporary names of a link being switched (relink) and of a copy being put back (restore), beside the path.
inline constexpr std::string_view kRelinkTemp = ".nexus-relink";
inline constexpr std::string_view kBackTemp = ".nexus-back";

// Ports with chain, real, exists, relink, keep, restore, prune and entries set; run and canary unset.
Ports posix_file_ports();

// How copy_of copies: Best is what the ports use (a clone, else hard links inside a directory, else bytes); Links
// skips the clone; Bytes copies every file's bytes. A file copied on its own is never hard-linked.
enum class CopyHow { Best, Links, Bytes };
// A copy of the file, directory or link `from` at `to` (which must not exist), fsynced; on failure nothing is left at
// `to` and `detail` says why. The ports' own copy, here for the tests.
bool copy_of(const std::string& from, const std::string& to, CopyHow how, std::string* detail);
// `path` and everything under it removed, never following a link (a directory without write permission is opened
// for its owner first); true when nothing is left.
bool remove_tree(const std::string& path);

} // namespace nexus::app::drivers::vendor_update

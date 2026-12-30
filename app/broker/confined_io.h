// nexus application, layer A7: file I/O confined beneath a held workspace root, for nexus_ssh copy_to/copy_from.
//
// A path check followed by an open by path is a race: any directory below the root can be swapped for a symlink in
// between (scp may run for many minutes), and O_NOFOLLOW guards only the last name. These calls never open a
// workspace file by its full path. They open the root, then reach the file from that handle:
//   Linux        openat2(root_fd, rel, RESOLVE_BENEATH | RESOLVE_NO_SYMLINKS | RESOLVE_NO_MAGICLINKS); where the
//                kernel or a seccomp filter refuses openat2, the walk below
//   POSIX        one component at a time, openat(dir_fd, name, O_DIRECTORY | O_NOFOLLOW) for each directory and
//                openat(dir_fd, name, O_NOFOLLOW) for the file
//   Windows      the root opened as itself; then each name opened relative to the handle before it (NtCreateFile
//                with RootDirectory, FILE_OPEN_REPARSE_POINT and, where the OS has it, OBJ_DONT_REPARSE), every
//                component refused if it is a reparse point, every directory held without FILE_SHARE_DELETE until
//                the copy is done; last, the file's GetFinalPathNameByHandle must lie under the root's
// The file reached must be a regular file with one link (a hard link could alias a file outside the root). scp
// itself only ever sees a broker-private staging file; these calls move bytes between it and the workspace.
#pragma once

#include <atomic>
#include <cstdint>
#include <string>

namespace nexus::app::broker {

// Copies the regular file at <root>/<rel> into staged_path (created new, 0600). rel is '/'-separated, relative,
// without '.', '..' or empty components; root is the canonical root the path check matched.
// At most the size the source had when it was opened is copied (a file that keeps growing ends too). `cancel`, when
// given, ends the copy (false). With `keep_mode` the staged file gets the source's permission bits (never setuid,
// setgid or sticky), as v1's copy_out_of_home; else it is 0600. A source over `most` bytes is refused unread, and
// `too_large` says so.
bool confined_stage_copy_to(const std::string& root, const std::string& rel, const std::string& staged_path,
                            std::string& why, const std::atomic<bool>* cancel = nullptr, bool keep_mode = false,
                            std::uint64_t most = UINT64_MAX, bool* too_large = nullptr);

// Puts the bytes of staged_path at <root>/<rel>: a new file (0600), or in place of a regular one-link file, whose mode it
// keeps. On POSIX the folders on the way that are not there are made, and the bytes are written beside the file and take its
// name when they are all there: a copy that fails, or that `cancel` ends, leaves what was there whole. (On Windows the
// folders must be there and the file is written in place.)
bool confined_commit_copy_from(const std::string& staged_path, const std::string& root, const std::string& rel,
                               std::string& why, const std::atomic<bool>* cancel = nullptr);

// Reads the regular one-link file at <root>/<rel> (reached as above) into out, refusing one over max_bytes. why is a
// short reason without a path: no such file, a symbolic link on the way, not a regular file, other hard links, or
// over the limit (then too_large is set).
bool confined_read_bytes(const std::string& root, const std::string& rel, std::uint64_t max_bytes, std::string& out,
                         bool& too_large, std::string& why);

// Whether anything (a file, a directory, a link) is at <root>/<rel>, the directories on the way reached as above.
// Advisory: confined_create_new is what refuses to write over one.
bool confined_exists(const std::string& root, const std::string& rel);

// Creates <root>/<rel> new (0600) with bytes, never over anything there (exists is set then) nor through a link; a
// part-written file is removed.
bool confined_create_new(const std::string& root, const std::string& rel, const std::string& bytes, bool& exists,
                         std::string& why);

// Makes <root>/<name> new, a folder only the login may open (0700); false, with why, when anything is there. (Not on Windows.)
bool confined_make_folder(const std::string& root, const std::string& name, std::string& why);

// Takes the file <root>/<rel> away, reached as above; one that is not there is nothing.
void confined_remove_file(const std::string& root, const std::string& rel);

// Tests only: skip openat2 on Linux so the component walk is exercised there too.
void confined_io_force_walk_for_tests(bool on);

}  // namespace nexus::app::broker

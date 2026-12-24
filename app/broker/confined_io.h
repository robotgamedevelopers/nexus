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

// Writes the bytes of staged_path into <root>/<rel>, creating it (0600) or truncating a regular one-link file.
// `cancel`, when given and set before the destination is opened, leaves it untouched; later, it ends the copy (false).
bool confined_commit_copy_from(const std::string& staged_path, const std::string& root, const std::string& rel,
                               std::string& why, const std::atomic<bool>* cancel = nullptr);

// Reads the regular one-link file at <root>/<rel> (reached as above) into out, refusing one over max_bytes. why is a
// short reason without a path: no such file, a symbolic link on the way, not a regular file, other hard links, or
// over the limit (then too_large is set).
bool confined_read_bytes(const std::string& root, const std::string& rel, std::uint64_t max_bytes, std::string& out,
                         bool& too_large, std::string& why);

struct ConfinedCopy {
    std::uint64_t size = 0;  // the bytes copied; with too_large, the size the file had
    std::string sha256;      // theirs, in hex
    bool too_large = false;
    bool exists = false;     // something is at the destination
    bool from_source = false;  // the refusal is the source's
    std::string why;         // a short reason without a path
};
// Copies the regular one-link file at <from_root>/<from_rel> to a new file (0600) at <to_root>/<to_rel>, both reached as
// above, in pieces: no more than a piece is ever in memory. Never over anything there nor through a link, never more
// than max_bytes, and synced before it is a success. With want_sha256, bytes that hash to anything else are a refusal.
// A refused or cancelled copy leaves no file (unless its directory can no longer be opened to remove it). The source's refusals: no such file, goes through a symbolic link, is not
// a regular file, has other hard links, is over the limit.
bool confined_copy_new(const std::string& from_root, const std::string& from_rel, std::uint64_t max_bytes,
                       const std::string& to_root, const std::string& to_rel, const std::string& want_sha256,
                       const std::atomic<bool>& cancel, ConfinedCopy& out);

// Makes the name of the file at <root>/<rel> durable: its directory, reached as above, is synced.
bool confined_sync_parent(const std::string& root, const std::string& rel);

// Whether anything (a file, a directory, a link) is at <root>/<rel>, the directories on the way reached as above.
// Advisory: confined_create_new is what refuses to write over one.
bool confined_exists(const std::string& root, const std::string& rel);

// Creates <root>/<rel> new (0600) with bytes, never over anything there (exists is set then) nor through a link; a
// part-written file is removed.
bool confined_create_new(const std::string& root, const std::string& rel, const std::string& bytes, bool& exists,
                         std::string& why);

// Tests only: skip openat2 on Linux so the component walk is exercised there too.
void confined_io_force_walk_for_tests(bool on);

}  // namespace nexus::app::broker

// A file the person attached to a prompt, placed on the server in the session's working directory, so the AI can
// read it by the path the prompt names. These are v1.0.80's rules (tools/nexus-receive, the program v1's window ran
// over ssh for each attachment), the same checks in the same order:
//
//   - the name: not empty, not `.` or `..`, at most 255 bytes, no control character, no `/`, `\` or DEL;
//   - the size: at most kMaxAttachmentBytes;
//   - the working directory: absolute, with no `..` part, and walked from `/` one part at a time by descriptor,
//     never following a symlink (O_DIRECTORY | O_NOFOLLOW), so the AI renaming or relinking a folder on the way
//     while the file arrives cannot send it elsewhere;
//   - `incoming/` made there (0700) if it is not, and the working directory synced after it is made;
//   - a new folder of 24 random hex digits in `incoming/` (0700), the bytes written to a temporary name in it
//     (O_CREAT | O_EXCL, 0600) and synced, then renamed to the name; the folder and `incoming/` synced after;
//   - on any failure the temporary file and the new folder are removed.
//
// The answer is the path relative to the working directory, `incoming/<folder>/<name>`, given only once it would
// survive a power loss. A refusal is a code, never words: scripts/views/attachments.star words it for the person.
#pragma once

#include <cstddef>
#include <cstdint>
#include <functional>
#include <string>
#include <string_view>
#include <vector>

namespace nexus::app::engine {

// v1.0.80's bound on one attachment (tools/nexus-receive MAX_BYTES, src/frame_host.h kMaxAttachmentBytes).
inline constexpr std::size_t kMaxAttachmentBytes = 32u * 1024u * 1024u;
// v1.0.80 src/frame_host.h kMaxAttachmentsHeld: four files, the most staged at once.
inline constexpr std::size_t kMaxStagedAttachmentBytes = 4u * kMaxAttachmentBytes;
inline constexpr std::size_t kMaxAttachmentNameBytes = 255u;

struct AttachmentPlacement {
    bool ok = false;
    // When ok: `incoming/<folder>/<name>`, relative to the working directory.
    std::string path;
    // When !ok: the code (e.g. "bad-name") and, for some, a detail the words use (the system's error).
    std::string refusal;
    std::string detail;
};

struct AttachmentTarget {
    // The session's working directory (its project directory), absolute.
    std::string working_dir;
    // 12 random bytes as 24 hex digits for the new folder's name; empty means the system's random source.
    // Tests give their own, so a test can make a name that is already there.
    std::function<std::string()> folder_name;
    // Tests only: runs after the working directory is opened by descriptor and before anything is written, so a
    // test can swap a folder on the way for a symlink and see the file still land where it was opened.
    std::function<void()> before_write;
    // Tests only: every descriptor synced, in order, as (device, inode) of what it names.
    std::function<void(std::uint64_t dev, std::uint64_t ino)> on_sync;
};

// Whether `name` is a name an attachment may have (v1 nexus-receive's check); false with the code otherwise.
bool attachment_name_ok(std::string_view name);

// Places `bytes` as `name` in `target`, by every rule above. Blocks on the file system: run it off the engine's
// loop (the async job coordinator), never on it.
AttachmentPlacement place_attachment(const AttachmentTarget& target, std::string_view name,
                                     const std::vector<std::uint8_t>& bytes);

}  // namespace nexus::app::engine

// An image an AI's reply names by its path (`![what](/abs/path.png)`), read on the server for the window that
// shows the reply. The window is a client: it asks for the blob `reply-image:<session>:<path>`
// (app/sync/reply_image_id.h), and nothing in that id is trusted. The file is read only from where the
// session's AI could read it already, and only if its bytes are a PNG, JPEG, GIF or WebP image. These are
// v1.0.80's rules (src/server/reply_image.cpp, src/image_check.cpp), the same checks in the same order:
//
//   - the path's shape: absolute, at most 4096 bytes, no control character, no `.`, `..` or empty part;
//   - every symlink resolved, the file it names under the session's project directory and under none of the
//     denied folders (the home's login folders, the session's keep-out directories, another AI's directory);
//   - opened without following a last symlink (O_NOFOLLOW, and O_NONBLOCK so a FIFO never waits), then the
//     opened descriptor checked again: a regular file (fstat) of one name, whose path as the system now knows
//     it resolves to what was checked (a folder on the way swapped for a symlink shows here);
//   - not empty, at most kMaxReplyImageBytes, and its bytes an image within the side and pixel bounds.
//
// A refusal is a code, never words: scripts/views/reply_images.star words it for the person.
#pragma once

#include "app/common/image_extent.h"

#include <cstddef>
#include <cstdint>
#include <functional>
#include <string>
#include <string_view>
#include <vector>

namespace nexus::app::engine {

// v1.0.80's bounds on one image a reply shows (src/image_check.h): its bytes, each side, its pixels.
inline constexpr std::size_t kMaxReplyImageBytes = common::image_extent::kMaxImageBytes;
inline constexpr std::uint32_t kMaxReplyImageSide = common::image_extent::kMaxImageSide;
inline constexpr std::uint64_t kMaxReplyImagePixels = common::image_extent::kMaxImagePixels;

enum class ReplyImageKind { None, Png, Jpeg, Gif, Webp };

struct ReplyImageFacts {
    ReplyImageKind kind = ReplyImageKind::None;
    std::uint32_t width = 0;
    std::uint32_t height = 0;
};

// Where a session's reply images may come from: under one of `roots`, under none of `denied`. Each absolute,
// as given; read_reply_image resolves them.
struct ReplyImageScope {
    std::vector<std::string> roots;
    std::vector<std::string> denied;
    // Tests only: runs after the path is resolved and judged, before it is opened, so a test can swap a
    // folder on the way for a symlink and see the opened file checked again.
    std::function<void()> before_open;
};

struct ReplyImageRead {
    bool ok = false;
    std::vector<std::uint8_t> bytes;
    ReplyImageFacts facts;
    // When !ok: the code (e.g. "outside-project") and, for some, a detail the words use (a size, an extent).
    std::string refusal;
    std::string detail;
};

// The folders under a home that hold logins and keys, which no reply image ever comes from (v1 homeDenied).
// Nexus's own among them (wall::nexus_dirs, with the running server's `state_dir`), but not one `project` lies inside:
// a project under state/work holds nothing of the server's.
std::vector<std::string> home_login_folders(const std::string& home, const std::string& state_dir = {}, const std::string& project = {});

// The path's own shape; false with the code otherwise.
bool reply_image_path_shape(std::string_view path, std::string* code);

// Whether `bytes` are one image a reply shows; false with the code (and detail) otherwise.
bool check_reply_image_bytes(const std::vector<std::uint8_t>& bytes, ReplyImageFacts* facts, std::string* code,
                             std::string* detail);

// Reads the image at `path` within `scope`, by every rule above. Blocks on the file system: run it off the
// engine's loop (the async job coordinator), never on it.
ReplyImageRead read_reply_image(const ReplyImageScope& scope, const std::string& path);

}  // namespace nexus::app::engine

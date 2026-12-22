// The blob id a window asks the server for when a reply names an image by its path:
// `reply-image:<session>:<path>`. The session is the conversation whose reply names the image, as its
// decimal id (no sign, no leading zero); the path is the reply's own, byte for byte. The server reads
// the file only from where that session's AI may read (app/engine/reply_image.h), so the id has to
// say which session it is for: a path alone would leave the server to guess whose project it is in.
#pragma once

#include <cstdint>
#include <string>
#include <string_view>

namespace nexus::app::sync {

inline constexpr std::string_view kReplyImageBlobPrefix = "reply-image:";

inline std::string reply_image_blob_id(std::uint64_t session_id, std::string_view path) {
    std::string id(kReplyImageBlobPrefix);
    id += std::to_string(session_id);
    id += ':';
    id.append(path.data(), path.size());
    return id;
}

// True for a well-formed reply image id: the prefix, a session id of 1 to 20 digits with no leading
// zero, a colon, and a path that is not empty. The path is not judged here; the server judges it.
inline bool parse_reply_image_blob_id(std::string_view id, std::string& session, std::string& path) {
    session.clear();
    path.clear();
    if (id.substr(0, kReplyImageBlobPrefix.size()) != kReplyImageBlobPrefix) return false;
    id.remove_prefix(kReplyImageBlobPrefix.size());
    const std::size_t colon = id.find(':');
    if (colon == std::string_view::npos || colon == 0 || colon > 20 || id[0] == '0') return false;
    for (std::size_t i = 0; i < colon; ++i) {
        if (id[i] < '0' || id[i] > '9') return false;
    }
    if (colon + 1 >= id.size()) return false;
    session.assign(id.data(), colon);
    path.assign(id.data() + colon + 1, id.size() - colon - 1);
    return true;
}

}  // namespace nexus::app::sync

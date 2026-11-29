// An image an AI's reply names by its path (`![what](/abs/path.png)`), read on the server for the window that shows the
// reply (docs/policy.md "Images in replies"). The window may run on another machine, so it never reads its own disk: it
// asks over ssh, `nexus-server reply-image <session> <path>`, and this reads the file there, only from where the
// session's AI could read it already, and only if it is a PNG, JPEG, GIF or WebP image by its bytes (image_check.h).
//
// Why this shows nothing the AI could not: the AI can read every file under its working directory (limited or not, its
// sandbox reads there: docs/secrets.md "A limited AI"), and it could already put any such file's bytes in its reply as
// text, which the window shows. The scope here is narrower than that: the session's working directory alone, without
// the home's credential folders, without the ais.json "limit_keeps_out" directories, and without any other AI's
// directory inside it.

#pragma once

#include "image_check.h"

#include <string>
#include <vector>

namespace nexus::server {

// Where a session's reply images may come from: under one of `roots`, under none of `denied`. Each as given (absolute);
// readReplyImage resolves them.
struct ImageScope {
    std::vector<std::string> roots;
    std::vector<std::string> denied;
};

// The folders under the home that hold logins and keys, which no reply image ever comes from, wherever a root is.
std::vector<std::string> homeDenied(const std::string& home);

// The path's own shape: absolute, at most 4096 bytes, no control characters, no `.` or `..` component, no `//`.
bool replyImagePathShape(const std::string& path, std::string* why);

// Reads the image at `path` for a window: the path's shape, then every symlink resolved, the file it names under a
// root and under no denied folder, a regular file, at most kMaxImageBytes, and its bytes an image (checkImage). The
// file is opened without following a last symlink, and the path of what was opened is checked again, so a link swapped
// in between is refused. False with the reason, in words for the person, otherwise.
bool readReplyImage(const ImageScope& scope, const std::string& path, std::string* bytes, ImageFacts* facts,
                    std::string* why);

} // namespace nexus::server

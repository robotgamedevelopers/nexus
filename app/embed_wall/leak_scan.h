// nexus embed, part B: the leak scan. After a session, the logs, the transcript, the session directory and any
// recording output are searched for the grant's token in every form a program might write it in; a hit fails the
// session's suite. A finding names the file and the form, never the bytes.
//
// The forms are those app/vault's redactor knows (raw, base64 and base64url padded and not, hex in both cases, URL
// encoding in both cases) plus base64 of the token at each of the three byte alignments it can take inside a longer
// encoded blob (the stable middle of the encoding, which any base64 of a buffer holding the token contains).
#pragma once

#include <cstddef>
#include <string>
#include <string_view>
#include <vector>

namespace nexus::app::embed_wall::leak {

struct Form {
    std::string name;   // "raw", "base64", "base64url-unpadded", "hex-lower", "base64-at-offset-1", ...
    std::string bytes;  // what to search for; never printed
};

// Tokens shorter than this are refused (a short needle matches by chance).
inline constexpr std::size_t kMinToken = 16;

std::vector<Form> forms_of(std::string_view token);

struct Finding {
    std::string where;  // a path, or the label given for a buffer
    std::string form;
};

// Each form found in `text`, as findings labelled `where`.
std::vector<Finding> scan_text(std::string_view text, const std::vector<Form>& forms, const std::string& where);

// Every regular file under each path (a file or a directory, walked without following symlinks), read whole.
// Unreadable entries are findings too (form "unreadable"): a scan that cannot look does not pass.
std::vector<Finding> scan_paths(const std::vector<std::string>& paths, const std::vector<Form>& forms);

std::string base64(std::string_view in, bool url, bool pad);

}  // namespace nexus::app::embed_wall::leak

#pragma once

#include <cstdint>
#include <map>
#include <string>

namespace nexus::server {

inline constexpr std::size_t kMaxTemplateBytes = 64 * 1024;

// A path absent from leaves but present in revisions was removed at that revision.
// Each leaf holds a JSON value, including the quotes around a string.
struct ClientTemplate {
    std::string origin;
    std::uint64_t revision{};
    std::map<std::string, std::string> leaves;
    std::map<std::string, std::uint64_t> revisions;
};

// Pure operations shared by the window and the server.
bool parseTemplate(const std::string& bytes, ClientTemplate& out, std::string& why);
bool templateLeaves(const std::string& configJSON, std::map<std::string, std::string>& leaves, std::string& why);
// Empty on a malformed value or conflicting paths such as "font" and "font.size".
// A window never publishes these leaves. Local preference documents use the policy
// reader's 2 MiB limit even when the template itself must fit in a much smaller frame.
bool localConfigLeaves(const std::string& configJSON, std::map<std::string, std::string>& leaves, std::string& why);
std::string templateConfig(const std::map<std::string, std::string>& leaves);

// The server publishes the window's validated preferences only on explicit promotion.
// A successful set returns the entire published document as the source window's stamp.
// A missing template reads successfully with empty bytes.
bool setTemplate(const std::string& dir, const std::string& configJSON, std::string& stamp, std::string& why);
bool getTemplate(const std::string& dir, std::string& bytes, std::string& why);

} // namespace nexus::server

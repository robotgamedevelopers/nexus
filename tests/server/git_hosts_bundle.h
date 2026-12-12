// A server policy bundle for a test: this checkout's packaged server rules (policy/rules/server.star, commands.star and server/*.star,
// read from NEXUS_POLICY_RULES) with the shipped config.json and one more key, git_hosts, set to the JSON text given.
// The packaged rules alone (no bundle) have no second git host, as a new install has none; a test of one applies this
// bundle, as `nexus-policy apply server` would a profile whose config.json names the host. Written to the path given,
// in the test's own working directory.
#pragma once

#include <cstdio>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <string>

namespace nexus::test {

inline std::string jsonQuoted(const std::string& text) {
    std::string out = "\"";
    for (const char raw : text) {
        const auto c = static_cast<unsigned char>(raw);
        if (c == '"') out += "\\\"";
        else if (c == '\\') out += "\\\\";
        else if (c == '\n') out += "\\n";
        else if (c == '\t') out += "\\t";
        else if (c == '\r') out += "\\r";
        else if (c < 0x20) {
            char buf[8];
            std::snprintf(buf, sizeof buf, "\\u%04x", static_cast<unsigned>(c));
            out += buf;
        } else out += raw;
    }
    return out + "\"";
}

inline std::string slurp(const std::filesystem::path& path) {
    std::ifstream in(path, std::ios::binary);
    return std::string(std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>());
}

// Empty when written, else why not.
inline std::string writeGitHostsBundle(const std::string& rules, const std::string& path, const std::string& gitHosts) {
    namespace fs = std::filesystem;
    std::string sources;
    const auto add = [&](const std::string& name, const fs::path& file) {
        sources += (sources.empty() ? "" : ",") + jsonQuoted(name) + ":" + jsonQuoted(slurp(file));
    };
    std::error_code ec;
    if (!fs::is_regular_file(fs::path(rules) / "server.star", ec)) return rules + " has no server.star";
    add("server.star", fs::path(rules) / "server.star");
    add("commands.star", fs::path(rules) / "commands.star");
    for (const auto& entry : fs::directory_iterator(fs::path(rules) / "server", ec))
        if (entry.path().extension() == ".star") add("server/" + entry.path().filename().string(), entry.path());
    std::string config = slurp(fs::path(rules) / "config.json");
    const auto brace = config.find('{');
    if (brace == std::string::npos) return "the shipped config.json is no object";
    config.insert(brace + 1, "\"git_hosts\":" + gitHosts + ",");
    std::ofstream out(path, std::ios::binary | std::ios::trunc);
    out << "{\"version\":1,\"side\":\"server\",\"sources\":{" << sources << "},\"config\":" << config << "}";
    out.close();
    return out ? std::string() : "cannot write " + path;
}

} // namespace nexus::test

// Compact shaping for show and queue responses (exact C++17 port of tools/sprint/shape.go).
#pragma once

#include <cstddef>
#include <string>
#include <vector>

namespace nexus::sprint_tool {

constexpr std::size_t kSummaryCap = 16u << 10;
constexpr std::size_t kQueueLines = 40u;

struct Result {
    std::string output;
    int code = 0;
    std::size_t total_output_bytes = 0;
};

struct FramedOutput {
    std::vector<std::string> lines;
    std::string next;
};

struct BodyParts {
    std::vector<std::string> head;
    std::string object;
    std::string next;
    bool found = false;
};

FramedOutput framed(const std::string& out);
BodyParts body_of(const std::string& out);
std::string shaped(const std::string& verb, const std::vector<std::string>& args, const std::string& out);
bool snapshot_summary(const std::string& out, std::string& summary_out);
bool identity_of(const std::string& out, Result& res_out);

}  // namespace nexus::sprint_tool

#pragma once

// Claude Code's name for the session, read from that session's transcript.
// drivers/claude/src/session-title.ts. The SDK stream carries neither title, so the server reads the file the
// driver reads: <account home>/.claude/projects/<working directory, every character but A-Z a-z 0-9 made
// "-">/<session id>.jsonl. A custom-title wins over an ai-title. The last of each kind holds. Empty is never
// a name. Nothing here is stored; the name that is kept goes through the harness half the other harnesses use.

#include <cstdint>
#include <string>
#include <string_view>

namespace nexus::app::drivers {

// One read's most, as session-title.ts kTitleChunk. A check reads only whole lines, and reads again from where
// the last whole line ended.
inline constexpr std::uint64_t kClaudeTitleChunk = 1u << 20;
// The server's own bound. v1 has no file cap; a transcript larger than this is left untouched.
inline constexpr std::uint64_t kClaudeTitleCap = 8u << 20;

// A session id safe to use as one file name. Anything else is not opened.
inline bool claude_session_id_ok(std::string_view id) {
    if (id.empty() || id.size() > 128 || id == "." || id == "..") return false;
    for (const char ch : id) {
        const auto c = static_cast<unsigned char>(ch);
        const bool ok = (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '.' ||
                        c == '_' || c == '-';
        if (!ok) return false;
    }
    return true;
}

// The folder Claude keeps a project's transcripts in (session-title.ts projectFolder).
inline std::string claude_project_folder(std::string_view project_dir) {
    std::string out;
    out.reserve(project_dir.size());
    for (const char ch : project_dir) {
        const auto c = static_cast<unsigned char>(ch);
        if ((c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9')) out.push_back(static_cast<char>(c));
        else out.push_back('-');
    }
    return out;
}

struct ClaudeTitleState {
    std::string session;
    std::string path;
    std::uint64_t off = 0;
    std::string custom;
    std::string ai;
    std::string said;
};

// In memory on the session. Not a snapshot and not a store record.
struct ClaudeTitleMemory {
    ClaudeTitleState state;
    bool due = false;
    bool inflight = false;
    std::uint64_t epoch = 0;
};

// A new session id is read from its start. The last name this process said stays, so the same name is not said again.
inline void claude_title_learn(ClaudeTitleMemory& memory, std::string_view id) {
    if (!claude_session_id_ok(id)) {
        const std::string said = memory.state.said;
        const bool inflight = memory.inflight;
        const auto epoch = memory.epoch;
        memory = {};
        memory.state.said = said;
        memory.inflight = inflight;
        memory.epoch = epoch;
        memory.due = false;
        ++memory.epoch;
        return;
    }
    if (memory.state.session != id) {
        const std::string said = memory.state.said;
        const bool inflight = memory.inflight;
        const auto epoch = memory.epoch;
        memory = {};
        memory.state.said = said;
        memory.inflight = inflight;
        memory.epoch = epoch;
        memory.state.session = std::string(id);
    }
    memory.due = true;
    ++memory.epoch;
}

struct ClaudeTitleRequest {
    std::string account_home;
    std::string project_dir;
    ClaudeTitleState state;
    std::uint64_t cap = kClaudeTitleCap;
};

struct ClaudeTitleResult {
    enum class Code : char {
        Absent = 'A',   // no file: nothing changes
        Huge = 'H',     // larger than the cap: nothing changes
        Refused = 'R',  // a link, or not a regular file: nothing changes
        Ready = 'E',    // whole lines were applied; `say` is empty when the name is unchanged
        Failed = 'F',   // the read did not finish
    };
    Code code = Code::Failed;
    ClaudeTitleState state;
    std::string say;
};

struct ClaudeTitleJob {
    std::string ai_name;
    std::string vendor_id;
    std::uint64_t epoch = 0;
    ClaudeTitleRequest request;
};

// `bytes` are the file from state.off onward. Only whole lines count. A trailing partial line is left for the next read.
void take_claude_title_bytes(ClaudeTitleState& state, std::string_view bytes, std::string& say);

// Off the loop. Opens only `<session>.jsonl`, and does not follow a link to that file.
ClaudeTitleResult read_claude_session_title(const ClaudeTitleRequest& request);

std::string encode_claude_title_result(const ClaudeTitleResult& result);
ClaudeTitleResult decode_claude_title_result(std::string_view bytes);

}  // namespace nexus::app::drivers

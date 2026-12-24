#include "judge.h"

#include <exception>

namespace nexus::guards {

namespace {

/** A read that failed: the call is refused with its cause (v1: the hook's catch). */
struct Unchecked {
    std::string cause;
};

}  // namespace

Judgement judge_tool_call(const ToolCall& call, const GuardRules& rules, const JudgeReads& reads) {
    Judgement out;
    if (!call.command || !is_shell_tool(call.tool_name)) return out;
    const std::string& command = *call.command;
    const std::string at = call.cwd.empty() ? reads.fallback_cwd : call.cwd;
    try {
        if (rules.kill) {
            const auto table = [&]() {
                std::vector<ProcRow> rows;
                std::string cause;
                if (!reads.table || !reads.table(rows, cause)) throw Unchecked{cause.empty() ? "process_table" : cause};
                return rows;
            };
            if (const auto r = nexus_kill_refusal(command, table, reads.server, reads.harness)) {
                out.kind = Judgement::Kind::kill;
                out.json = to_json(*r);
                return out;
            }
        }
        if (rules.ssh_identity) {
            const auto allow = [&]() {
                std::optional<std::string> text;
                std::string cause;
                if (!reads.allow_text || !reads.allow_text(text, cause)) throw Unchecked{cause.empty() ? "allow_list_read" : cause};
                if (!text) return default_ssh_allow();
                std::vector<std::string> list;
                if (!parse_ssh_allow(*text, list, cause)) throw Unchecked{cause};
                return list;
            };
            if (const auto r = ssh_identity_refusal(command, at, reads.home, allow, reads.realpath)) {
                out.kind = Judgement::Kind::ssh_identity;
                out.json = to_json(*r);
                return out;
            }
        }
    } catch (const Unchecked& u) {
        out = Judgement{Judgement::Kind::unchecked, "", u.cause};
    } catch (const std::exception&) {
        out = Judgement{Judgement::Kind::unchecked, "", "judge_failed"};
    }
    return out;
}

std::string encode_judgement(const Judgement& j) {
    switch (j.kind) {
        case Judgement::Kind::allow: return "allow";
        case Judgement::Kind::ssh_identity: return "ssh_identity\n" + j.json;
        case Judgement::Kind::kill: return "kill\n" + j.json;
        case Judgement::Kind::unchecked: return "unchecked\n" + j.cause;
    }
    return "unchecked\njudge_failed";
}

Judgement decode_judgement(const std::string& text) {
    const size_t nl = text.find('\n');
    const std::string head = text.substr(0, nl);
    const std::string body = nl == std::string::npos ? "" : text.substr(nl + 1);
    if (head == "allow" && nl == std::string::npos) return {};
    if (head == "ssh_identity" && !body.empty()) return {Judgement::Kind::ssh_identity, body, ""};
    if (head == "kill" && !body.empty()) return {Judgement::Kind::kill, body, ""};
    if (head == "unchecked" && !body.empty()) return {Judgement::Kind::unchecked, "", body};
    return {Judgement::Kind::unchecked, "", "judge_failed"};
}

}  // namespace nexus::guards

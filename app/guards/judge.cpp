#include "judge.h"

#include "roots.h"

#include <exception>

namespace nexus::guards {

namespace {

/** A read that failed: the call is refused with its cause (v1: the hook's catch). */
struct Unchecked {
    std::string cause;
};

/** v1 rootToolRefusal: a shell's command, and every path or pattern a file tool opens or searches. */
std::optional<std::string> root_tool_refusal(const ToolCall& call, const std::string& at, const JudgeReads& reads) {
    if (call.command && is_shell_tool(call.tool_name)) {
        if (auto why = root_refusal(*call.command, at, reads.fallback_cwd, reads.home, reads.realpath, reads.stop)) return why;
    }
    std::string words;
    for (const auto& [field, value] : call.paths) {
        if (value.empty()) continue;
        // A Grep pattern is a regular expression, not a path: only a path-shaped one, for the tools that take a path.
        if (field == "pattern" && ((call.tool_name != "Glob" && call.tool_name != "LS") || (value[0] != '/' && value[0] != '~'))) continue;
        words += " '";
        for (const char c : value) if (c != '\'') words += c;
        words += "'";
    }
    if (words.empty()) return std::nullopt;
    return root_refusal("ls" + words, at, reads.fallback_cwd, reads.home, reads.realpath, reads.stop);
}

}  // namespace

bool is_later_work(const std::string& tool_name, bool durable) {
    return (tool_name == "CronCreate" && durable) || tool_name == "RemoteTrigger";
}

Judgement judge_tool_call(const ToolCall& call, const GuardRules& rules, const JudgeReads& reads) {
    Judgement out;
    if (rules.later_work && is_later_work(call.tool_name, call.durable)) {
        out.kind = Judgement::Kind::later_work;
        out.json = call.tool_name;
        return out;
    }
    const std::string at = call.cwd.empty() ? reads.fallback_cwd : call.cwd;
    try {
        if (rules.root) {
            if (auto why = root_tool_refusal(call, at, reads)) {
                out.kind = Judgement::Kind::root;
                out.json = std::move(*why);
                return out;
            }
        }
        if (!call.command || !is_shell_tool(call.tool_name)) return out;
        const std::string& command = *call.command;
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
        case Judgement::Kind::later_work: return "later_work\n" + j.json;
        case Judgement::Kind::root: return "root\n" + j.json;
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
    if (head == "later_work" && !body.empty()) return {Judgement::Kind::later_work, body, ""};
    if (head == "root" && !body.empty()) return {Judgement::Kind::root, body, ""};
    if (head == "unchecked" && !body.empty()) return {Judgement::Kind::unchecked, "", body};
    return {Judgement::Kind::unchecked, "", "judge_failed"};
}

}  // namespace nexus::guards

// A stand-in for Grok, or Antigravity, behind the real session manager: it runs one prompt at a time and says what the recorded
// grok 1.0.88 says around it (drivers/rpc/fixtures/grok-1.0.88-subagent-after-turn.json). No process, socket or time.
#pragma once

#include "json.h"
#include "sessions.h"

#include <deque>
#include <filesystem>
#include <memory>
#include <string>
#include <string_view>
#include <vector>

namespace nexus::app::drivers::grok_rig {

inline constexpr const char* kSid = "grok-session";

inline std::string notification(std::string_view method, std::string params) {
    return R"({"jsonrpc":"2.0","method":")" + std::string(method) + R"(","params":)" + std::move(params) + "}";
}
inline std::string update(std::string_view method, std::string_view sid, std::string_view body) {
    return notification(method, R"({"sessionId":")" + std::string(sid) + R"(","update":)" + std::string(body) + "}");
}
inline std::string runs(std::string_view prompt_id) {
    return notification("_x.ai/queue/changed", R"({"entries":[],"runningKind":"prompt","runningPromptId":")" +
                                                   std::string(prompt_id) + R"(","sessionId":")" + kSid + R"("})");
}
inline std::string text(std::string_view sid, std::string_view said) {
    return update("session/update", sid, R"({"content":{"text":")" + std::string(said) +
                                             R"(","type":"text"},"sessionUpdate":"agent_message_chunk"})");
}
inline std::string turn_completed(std::string_view prompt_id, std::string_view stop = "end_turn") {
    return update("_x.ai/session_notification", kSid,
                  R"({"sessionUpdate":"turn_completed","prompt_id":")" + std::string(prompt_id) +
                      R"(","stop_reason":")" + std::string(stop) +
                      R"(","usage":{"inputTokens":30,"cachedReadTokens":10,"cacheCreationTokens":0,"outputTokens":5}})");
}
inline std::string spawned(std::string_view child) {
    return update("_x.ai/session_notification", kSid,
                  R"({"sessionUpdate":"subagent_spawned","subagent_id":")" + std::string(child) +
                      R"(","description":"probe","model":"grok-fake"})");
}
inline std::string finished(std::string_view child, std::string_view output) {
    return update("_x.ai/session_notification", kSid,
                  R"({"sessionUpdate":"subagent_finished","subagent_id":")" + std::string(child) +
                      R"(","status":"completed","will_wake":true,"output":")" + std::string(output) + R"("})");
}

struct Rig {
    store::MemFs mem;
    std::unique_ptr<store::Store> store;
    MockProcessHost host;
    std::unique_ptr<DriverSessionManager> mgr;
    std::vector<std::string> written;
    std::deque<std::string> prompts;  // the ids of the session/prompt requests Grok was given and has not answered
    std::string billing;              // the result `_x.ai/billing` is answered with; "" answers nothing
    std::uint64_t now = 1000;
    bool ok = false;
    std::vector<std::unique_ptr<DriverSessionManager>> graveyard;

    // billed: what Grok's billing is answered with. room: the AI's working directory. Claude's stand-in takes each message in
    // as it comes.
    explicit Rig(Harness harness = Harness::Grok, std::string billed = {}, std::string room = {}) : billing(std::move(billed)) {
        host.set_reply_handler([this, harness](std::string_view line) {
            written.emplace_back(line);
            JsonValue v;
            std::vector<std::string> out;
            if (harness == Harness::Claude) {
                if (!parse_json(line, v).is_ok() || v.get_str("type") != "user") return out;
                if (const auto uuid = v.get_str("uuid")) {
                    out.push_back(R"({"type":"command_lifecycle","state":"completed","command_uuid":")" + *uuid + R"("})");
                } else {
                    prompts.push_back("claude");
                }
                return out;
            }
            if (!parse_json(line, v).is_ok() || !v.get("id")) return out;
            const std::string id = v.get("id")->dump();
            const std::string method = v.get_str("method").value_or("");
            if (method == "session/prompt") prompts.push_back(id);
            else if (method == "session/new")
                out.push_back(R"({"jsonrpc":"2.0","id":)" + id + R"(,"result":{"sessionId":")" + kSid + R"("}})");
            else if (method == "session/load") out.push_back(R"({"jsonrpc":"2.0","id":)" + id + R"(,"result":{}})");
            else if (method == "_x.ai/billing") {
                // The refusal flow asks with a `nexus-billing-N` id; the account check the base driver keeps
                // with a numeric one. The check is answered signed in when no billing body is given, so a turn
                // opens even then; a refusal question is only answered with the billing body.
                if (id.find("nexus-billing-") != std::string::npos) {
                    if (!billing.empty())
                        out.push_back(R"({"jsonrpc":"2.0","id":)" + id + R"(,"result":)" + billing + "}");
                } else if (!billing.empty()) {
                    out.push_back(R"({"jsonrpc":"2.0","id":)" + id + R"(,"result":)" + billing + "}");
                } else {
                    out.push_back(R"({"jsonrpc":"2.0","id":)" + id +
                                  R"(,"result":{"subscription_tier":"SuperGrok"}})");
                }
            }
            else if (method == "initialize") out.push_back(R"({"jsonrpc":"2.0","id":)" + id + R"(,"result":{"agentCapabilities":{"promptCapabilities":{"image":true}}}})");
            return out;
        });
        if (!store::Store::open(mem, "grok-rig", store::OpenOptions{}, store).is_ok()) return;
        if (!DriverSessionManager::open(*store, host, "srv1", "/srv", mgr).is_ok()) return;
        allow();
        SessionConfig cfg;
        cfg.session_id = "s";
        cfg.ai_name = "ada";
        cfg.harness = harness;
        if (harness != Harness::Claude) cfg.account = "acct";
        cfg.binary = "/bin/driver";
        const auto home = std::filesystem::current_path() / "grok-rig-home";  // its start writes there
        std::filesystem::create_directories(home);
        cfg.account_home = home.string();
        cfg.include_project_tools = false;
        if (!room.empty()) cfg.project_dir = room;
        ok = mgr->create_or_update_session(cfg).is_ok();
    }
    // The server dies, all it had only in memory with it, and another starts on the same store and a new Grok.
    bool server_dies() {
        DriverSessionManager* lost = mgr.release();  // its end is no orderly close
        graveyard.emplace_back(lost);
        prompts.clear();
        if (!DriverSessionManager::open(*store, host, "srv1", "/srv", mgr).is_ok()) return false;
        allow();
        return true;
    }
    void allow() {
        mgr->set_admin_authority([](const std::string&) { return true; });
        mgr->set_wall_wrapper([](const SessionConfig&, const HarnessLaunchOptions&, std::vector<std::string>& argv,
                                 std::vector<int>&) {
            argv.insert(argv.begin(), {"/test/wall-exec", "--"});
            return Status::ok();
        });
    }
    const SessionSnapshot& snap() const { return *mgr->session("s"); }
    bool poll() { return mgr->poll_session("s", 0, now += 10).is_ok(); }
    bool say(std::string_view line) {
        host.enqueue_stdout_all(line);
        return poll();
    }
    bool answer(std::string_view result) {
        const std::string id = prompts.front();
        prompts.pop_front();
        if (id == "claude") return say(R"({"type":"result","subtype":"success","is_error":false,"result":"r"})");
        return say(R"({"jsonrpc":"2.0","id":)" + id + R"(,"result":)" + std::string(result) + "}");
    }
    bool refuse(std::string_view error) {
        const std::string id = prompts.front();
        prompts.pop_front();
        return say(R"({"jsonrpc":"2.0","id":)" + id + R"(,"error":)" + std::string(error) + "}");
    }
    std::size_t wrote(std::string_view needle) const {
        std::size_t n = 0;
        for (const auto& w : written) n += w.find(needle) != std::string::npos ? 1 : 0;
        return n;
    }
    bool submit(std::string words) {
        const bool sent = mgr->submit_prompt("s", std::move(words), nullptr, false, now += 10).is_ok();
        return sent && poll() && poll();
    }
    std::string ai_text() const {
        std::string all;
        for (const auto& t : snap().transcript) {
            if (t.kind == SessionSnapshot::TranscriptItem::Kind::AiText) all += t.text + "|";
        }
        return all + snap().growing_text;
    }
};

} // namespace nexus::app::drivers::grok_rig

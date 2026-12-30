#pragma once

// A stand-in for Codex, Muse or Grok behind the real session manager, for the walks over their turns
// (harness_steers_walk.cpp, harness_own_turn_walk.cpp). It says nothing by itself: the walk gives each line of the
// harness's to the code when its step reads it. No process, socket or real time.

#include "json.h"
#include "muse_answers.h"
#include "sessions.h"

#include <cstdint>
#include <filesystem>
#include <functional>
#include <memory>
#include <string>
#include <string_view>
#include <vector>

namespace nexus::app::drivers::rpc_rig {

struct Rig {
    struct Call {
        std::string id, text;
    };
    Harness h;
    store::MemFs mem;
    std::unique_ptr<store::Store> store;
    MockProcessHost host;
    std::unique_ptr<DriverSessionManager> mgr;
    std::vector<Call> starts, steers;  // the prompts and the steers written to the harness
    std::size_t stops = 0;
    std::string goal_id;                // of the last goal it was asked to set
    std::function<void(std::string_view)> on_line;      // each line written to it
    std::uint64_t now = 1'000'000;
    bool ok = false;

    explicit Rig(Harness harness, const char* name) : h(harness) {
        host.ends_on_eof = true;
        host.set_reply_handler([this](std::string_view line) {
            JsonValue v;
            std::vector<std::string> out;
            if (!parse_json(line, v).is_ok() || !v.get_str("method")) return out;
            const std::string method = *v.get_str("method");
            const std::string id = v.get("id") ? v.get("id")->dump() : std::string();
            if (on_line) on_line(line);
            if (method == "turn/start" || method == "session/prompt") {
                starts.push_back({id, text_of(v)});
            } else if (method == "turn/steer") {
                steers.push_back({id, text_of(v)});
            } else if (method == "_x.ai/interject") {
                steers.push_back({id, v.get("params")->get_str("text").value_or("")});
            } else if (method == "turn/interrupt" || method == "session/cancel") {
                ++stops;
            } else if (method == "thread/goal/set") {   // the walk answers it, or not
                goal_id = id;
            } else if (h == Harness::Muse) {
                return muse_answers::at_start(line, "root");
            } else if (method == "session/new") {
                out.push_back(muse_answers::result(id, R"({"sessionId":"root"})"));
            } else if (method == "thread/start" || method == "thread/resume") {
                out.push_back(muse_answers::result(id, R"({"thread":{"id":"root"}})"));
            } else if (method == "account/read") {
                out.push_back(muse_answers::result(id, R"({"account":{"type":"chatgpt","planType":"plus"}})"));
            } else if (method == "_x.ai/billing") {
                out.push_back(muse_answers::result(id, R"({"subscription_tier":"SuperGrok"})"));
            } else if (!id.empty()) {
                out.push_back(muse_answers::result(id, "{}"));
            }
            return out;
        });
        if (!store::Store::open(mem, name, store::OpenOptions{}, store).is_ok()) return;
        if (!DriverSessionManager::open(*store, host, "srv1", "/srv", mgr).is_ok()) return;
        mgr->set_admin_authority([](const std::string&) { return true; });
        mgr->set_wall_wrapper([](const SessionConfig&, const HarnessLaunchOptions&, std::vector<std::string>& argv,
                                 std::vector<int>&) {  // the stand-in host starts nothing: that it would be walled is enough
            argv.insert(argv.begin(), {"/test/wall-exec", "--"});
            return Status::ok();
        });
        SessionConfig cfg;
        cfg.session_id = "s";
        cfg.ai_name = "ada";
        cfg.harness = h;
        cfg.binary = "/bin/driver";
        const auto home = std::filesystem::current_path() / (std::string(name) + "-home");
        std::filesystem::create_directories(home);
        cfg.account_home = home.string();
        cfg.include_project_tools = false;
        if (!mgr->create_or_update_session(cfg).is_ok() || !mgr->start_driver("s").is_ok()) return;
        for (int i = 0; i < muse_answers::kStartPolls; ++i) {
            if (!poll()) return;
        }
        ok = snap().vendor_session_id == "root";
    }
    static std::string text_of(const JsonValue& v) {
        const JsonValue* params = v.get("params");
        const JsonValue* input = params ? params->get("input") : nullptr;
        if (!input && params) input = params->get("prompt");
        std::string all;
        if (const auto* parts = input ? input->as_array() : nullptr) {
            for (const auto& p : *parts) all += p.get_str("text").value_or("") + "\n";
        }
        return all;
    }
    const SessionSnapshot& snap() const { return *mgr->session("s"); }
    const HarnessAdapter& adapter() const { return *mgr->adapter("s"); }
    bool poll() { return mgr->poll_session("s", 0, now += 10).is_ok(); }
    bool say(std::string_view line) {
        host.enqueue_stdout_all(line);
        return poll();
    }
    bool submit(std::string words, bool peer) {
        return mgr->submit_prompt("s", std::move(words), nullptr, peer, now += 10).is_ok() && poll();
    }
    std::string ai_text() const {
        std::string all;
        for (const auto& t : snap().transcript) {
            if (t.kind == SessionSnapshot::TranscriptItem::Kind::AiText) all += t.text + "|";
        }
        return all + snap().growing_text;
    }

    // The harness's lines about a turn of the AI's own thread.
    std::string started(const std::string& turn) const {
        if (h == Harness::Codex)
            return R"({"method":"turn/started","params":{"threadId":"root","turn":{"id":")" + turn + R"("}}})";
        return R"({"jsonrpc":"2.0","method":"turn/started","params":{"sessionId":"root","turnId":")" + turn + R"("}})";
    }
    std::string says(const std::string& turn, const std::string& words) const {
        if (h == Harness::Codex)
            return R"({"method":"item/completed","params":{"threadId":"root","turnId":")" + turn +
                   R"(","item":{"type":"agentMessage","id":"m-)" + words + R"(","text":")" + words + R"("}}})";
        return R"({"jsonrpc":"2.0","method":"item/completed","params":{"sessionId":"root","item":{"itemId":"m-)" + words +
               R"(","kind":"agentMessage","status":"completed","text":")" + words + R"(","turnId":")" + turn + R"("}}})";
    }
    std::string completed(const std::string& turn) const {
        if (h == Harness::Codex)
            return R"({"method":"turn/completed","params":{"threadId":"root","turn":{"id":")" + turn +
                   R"(","items":[],"status":"completed"}}})";
        return R"({"jsonrpc":"2.0","method":"turn/completed","params":{"sessionId":"root","turnId":")" + turn +
               R"(","terminal":"completed"}})";
    }
    std::string start_answer(const std::string& id, const std::string& turn) const {
        return muse_answers::result(id, h == Harness::Codex ? R"({"turn":{"id":")" + turn + R"("}})"
                                                            : R"({"status":"accepted","turnId":")" + turn + R"("})");
    }
};

inline const char* tla(bool v) { return v ? "TRUE" : "FALSE"; }

// xorshift, as the other walks' own.
struct Dice {
    std::uint64_t rng;
    explicit Dice(std::uint64_t seed) : rng(seed * 0x9e3779b97f4a7c15ULL + 1) {}
    int roll(std::uint64_t n) {
        rng ^= rng << 13;
        rng ^= rng >> 7;
        rng ^= rng << 17;
        return static_cast<int>(rng % n);
    }
};

}  // namespace nexus::app::drivers::rpc_rig

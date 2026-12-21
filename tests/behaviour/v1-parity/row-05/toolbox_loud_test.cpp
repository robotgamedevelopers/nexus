// v1 parity acceptance test, PORTS row 5: a toolbox (MCP host) failure reaches the tab while a harness call is
// still held (v1.0.72, PR #1708, roadmap t-fn-toolbox-loud). The expected behaviour is data, read from
// tests/fixtures/v1-parity/row-05/cases.json (see its README for the main 01058c7a source lines).
//
// It drives v2's homes for the row: HarnessAdapter::feed_vendor_line (app/drivers/adapters.cpp), the Codex launch
// flags (codex_config_overrides, app/drivers/wall_spec.cpp) and DriverSessionManager over a MockProcessHost
// (app/drivers/sessions.cpp). No real time, sockets, network or harness binaries.
//
// Usage: v1_parity_row05_test [path/to/cases.json]. Exit 0 when every case passes, 1 when any fails, 2 when the
// fixture cannot be read. Each case prints PASS or FAIL with what differed.

#include "adapters.h"
#include "json.h"
#include "process.h"
#include "protocol.h"
#include "sessions.h"
#include "status.h"
#include "wall_spec.h"
#include "store/fs.h"
#include "store/store.h"

#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <memory>
#include <optional>
#include <sstream>
#include <string>
#include <variant>
#include <vector>

#ifndef ROW05_FIXTURE
#define ROW05_FIXTURE "tests/fixtures/v1-parity/row-05/cases.json"
#endif

namespace {

using namespace nexus::app::drivers;
namespace st = nexus::app::store;
namespace fs = std::filesystem;

int g_pass = 0;
int g_fail = 0;

void report(const std::string& section, const std::string& name, const std::string& problem) {
    if (problem.empty()) {
        ++g_pass;
        std::printf("PASS [%s] %s\n", section.c_str(), name.c_str());
    } else {
        ++g_fail;
        std::printf("FAIL [%s] %s: %s\n", section.c_str(), name.c_str(), problem.c_str());
    }
}

std::string str_or(const JsonValue* v, std::string fallback = {}) {
    if (v && v->as_string()) return *v->as_string();
    return fallback;
}

std::optional<Harness> harness_from(std::string_view s) {
    for (Harness h : {Harness::Claude, Harness::Codex, Harness::Antigravity, Harness::Grok, Harness::Muse}) {
        if (harness_name(h) == s) return h;
    }
    return std::nullopt;
}

const proto::Error* first_error(const std::vector<proto::DriverMessage>& evs) {
    for (const auto& e : evs) {
        if (const auto* er = std::get_if<proto::Error>(&e)) return er;
    }
    return nullptr;
}

std::string shown_text(const std::vector<proto::DriverMessage>& evs) {
    std::string out;
    for (const auto& e : evs) {
        if (const auto* t = std::get_if<proto::Text>(&e)) out += t->delta;
    }
    return out;
}

const char* code_name(proto::ErrorCode c) {
    switch (c) {
        case proto::ErrorCode::Protocol: return "protocol";
        case proto::ErrorCode::NoCredential: return "no-credential";
        case proto::ErrorCode::SessionNotFound: return "session-not-found";
        case proto::ErrorCode::Harness: return "harness";
        case proto::ErrorCode::UsageLimit: return "usage-limit";
        case proto::ErrorCode::ModelLimit: return "model-limit";
        case proto::ErrorCode::RateLimit: return "rate-limit";
        case proto::ErrorCode::Unreachable: return "unreachable";
        case proto::ErrorCode::Other: return "other";
    }
    return "?";
}

// ---- codex_startup_status: the notification decoded by the Codex adapter, with or without a known root thread.
void codex_startup_status(const JsonValue& fx) {
    const std::string fix = str_or(fx.get("codex_fix"));
    const auto* cases = fx.get("codex_startup_status") ? fx.get("codex_startup_status")->as_array() : nullptr;
    if (!cases) return report("codex_startup_status", "fixture", "section missing");
    for (const JsonValue& c : *cases) {
        const std::string name = str_or(c.get("name"));
        HarnessAdapter adapter(Harness::Codex);
        std::vector<proto::DriverMessage> evs;
        if (const auto root = c.get_str("root_thread")) {
            JsonValue thread = JsonValue::object();
            (*thread.as_object_mut())["id"] = *root;
            JsonValue result = JsonValue::object();
            (*result.as_object_mut())["thread"] = std::move(thread);
            JsonValue answer = JsonValue::object();
            (*answer.as_object_mut())["id"] = 2;
            (*answer.as_object_mut())["result"] = std::move(result);
            if (!adapter.feed_vendor_line(answer.dump(), 0, evs).is_ok() || adapter.vendor_session_id() != *root) {
                report("codex_startup_status", name, "could not make the root thread known");
                continue;
            }
            evs.clear();
        }
        // The turn is open and its turn/start unanswered (active turn 1): the failure must not wait for it.
        const Status fs_ = adapter.feed_vendor_line(c.get("event")->dump(), 1, evs);
        const proto::Error* er = first_error(evs);
        std::string problem;
        if (c.get_bool("fails").value_or(false)) {
            const std::string want = str_or(c.get("cause"));
            if (!er) {
                problem = fs_.is_ok() ? "no failure: the notification was passed over, the turn stays held"
                                      : "feed refused the line: " + std::string(fs_.message());
            } else if (er->code != proto::ErrorCode::Harness) {
                problem = std::string("code ") + code_name(er->code) + ", want harness";
            } else if (er->cause != want) {
                problem = "cause \"" + er->cause + "\", want \"" + want + "\"";
            } else if (er->fix != fix) {
                problem = "fix \"" + er->fix + "\", want \"" + fix + "\"";
            } else if (!shown_text(evs).empty()) {
                problem = "text shown as the AI's words: " + shown_text(evs);
            }
        } else if (er) {
            problem = "failed the turn (\"" + er->cause + "\") on a notification v1 passes through";
        }
        report("codex_startup_status", name, problem);
    }
}

void other_harnesses_ignore(const JsonValue& fx) {
    const JsonValue* sec = fx.get("other_harnesses_ignore_codex_status");
    if (!sec || !sec->get("harnesses") || !sec->get("harnesses")->as_array())
        return report("other_harnesses", "fixture", "section missing");
    for (const JsonValue& hn : *sec->get("harnesses")->as_array()) {
        const std::string name = str_or(&hn);
        const auto h = harness_from(name);
        if (!h) {
            report("other_harnesses", name, "unknown harness");
            continue;
        }
        HarnessAdapter adapter(*h);
        std::vector<proto::DriverMessage> evs;
        (void)adapter.feed_vendor_line(sec->get("event")->dump(), 1, evs);
        const proto::Error* er = first_error(evs);
        report("other_harnesses", name, er ? "failed the turn: " + er->cause : "");
    }
}

// ---- antigravity_executor_error: the error text in two chunks split at every offset, the prompt unanswered.
std::string agy_chunk_line(std::string_view text) {
    JsonValue content = JsonValue::object();
    (*content.as_object_mut())["type"] = "text";
    (*content.as_object_mut())["text"] = std::string(text);
    JsonValue update = JsonValue::object();
    (*update.as_object_mut())["sessionUpdate"] = "agent_message_chunk";
    (*update.as_object_mut())["content"] = std::move(content);
    JsonValue params = JsonValue::object();
    (*params.as_object_mut())["sessionId"] = "agy-sid";
    (*params.as_object_mut())["update"] = std::move(update);
    JsonValue root = JsonValue::object();
    (*root.as_object_mut())["jsonrpc"] = "2.0";
    (*root.as_object_mut())["method"] = "session/update";
    (*root.as_object_mut())["params"] = std::move(params);
    return root.dump();
}

constexpr std::uint64_t kAgyPromptId = 3;

void agy_open(HarnessAdapter& agy) {
    std::vector<proto::DriverMessage> evs;
    (void)agy.feed_vendor_line(R"({"jsonrpc":"2.0","id":2,"result":{"sessionId":"agy-sid"}})", 0, evs, 100);
    agy.begin_turn_context(kAgyPromptId, "hello", false, false, 100);
    agy.set_turn_active(true);
}

std::vector<proto::DriverMessage> agy_feed(const std::string& message, std::size_t split, bool step_end) {
    HarnessAdapter agy(Harness::Antigravity);
    agy_open(agy);
    std::vector<proto::DriverMessage> evs;
    std::uint64_t now = 110;
    for (const std::string& part : {message.substr(0, split), message.substr(split)}) {
        if (part.empty()) continue;
        (void)agy.feed_vendor_line(agy_chunk_line(part), 1, evs, now++);
        if (first_error(evs)) return evs;
    }
    if (step_end) {
        (void)agy.feed_vendor_line(R"({"jsonrpc":"2.0","id":3,"result":{"stopReason":"end_turn"}})", 1, evs, now);
    }
    return evs;
}

void antigravity_executor_error(const JsonValue& fx) {
    const auto* cases = fx.get("antigravity_executor_error") ? fx.get("antigravity_executor_error")->as_array()
                                                             : nullptr;
    if (!cases) return report("antigravity_executor_error", "fixture", "section missing");
    for (const JsonValue& c : *cases) {
        const std::string name = str_or(c.get("name"));
        const std::string message = str_or(c.get("message"));
        const std::string want = str_or(c.get("cause"));
        const bool step_end = c.get_bool("step_end").value_or(false);
        std::string problem;
        std::size_t bad_splits = 0;
        for (std::size_t split = 0; split <= message.size(); ++split) {
            const auto evs = agy_feed(message, split, step_end);
            const proto::Error* er = first_error(evs);
            std::string p;
            if (!er) {
                p = "no failure; shown as the AI's words: \"" + shown_text(evs) + "\"";
            } else if (er->cause != want) {
                p = "cause \"" + er->cause + "\", want \"" + want + "\"";
            } else if (shown_text(evs).find("agent executor error") != std::string::npos) {
                p = "the executor error was also shown as the AI's words";
            }
            if (!p.empty()) {
                if (problem.empty()) problem = "at split " + std::to_string(split) + ": " + p;
                ++bad_splits;
            }
        }
        if (!problem.empty()) {
            problem += " (" + std::to_string(bad_splits) + " of " + std::to_string(message.size() + 1) + " splits)";
        }
        report("antigravity_executor_error", name, problem);
    }
    const auto* plain = fx.get("antigravity_not_an_error") ? fx.get("antigravity_not_an_error")->as_array()
                                                           : nullptr;
    if (!plain) return;
    for (const JsonValue& c : *plain) {
        const std::string message = str_or(c.get("message"));
        const auto evs = agy_feed(message, message.size() / 2, true);
        const proto::Error* er = first_error(evs);
        std::string problem;
        if (er) problem = "failed the turn: " + er->cause;
        else if (shown_text(evs) != str_or(c.get("shown_text"))) problem = "shown \"" + shown_text(evs) + "\"";
        report("antigravity_not_an_error", str_or(c.get("name")), problem);
    }
}

// ---- codex_launch: startup bounded on its own, the tool deadline left unbounded.
void codex_launch(const JsonValue& fx) {
    const JsonValue* sec = fx.get("codex_launch");
    if (!sec) return report("codex_launch", "fixture", "section missing");
    const std::uint64_t floor = sec->get_u64("tool_deadline_not_below_seconds").value_or(0);
    for (const JsonValue& adm : *sec->get("admin_variants")->as_array()) {
        const bool admin = adm.as_bool().value_or(false);
        WallOptions wall;
        wall.admin = admin;
        wall.cwd = "/work";
        wall.mcp_socket = str_or(sec->get("mcp_socket"));
        const auto argv = codex_config_overrides(wall, "", "", sec->get_bool("with_project_tools").value_or(true), 0);
        std::string problem;
        for (const JsonValue& must : *sec->get("must_contain")->as_array()) {
            bool found = false;
            for (const auto& a : argv) found = found || a == str_or(&must);
            if (!found) problem += "missing " + str_or(&must) + "; ";
        }
        bool saw_tool_deadline = false;
        for (const auto& a : argv) {
            for (std::string_view key : {"tool_timeout_seconds=", "mcp_servers.nexus.tool_timeout_sec="}) {
                if (a.rfind(key, 0) != 0) continue;
                saw_tool_deadline = true;
                const std::uint64_t v = std::strtoull(a.c_str() + key.size(), nullptr, 10);
                if (v < floor) problem += "tool deadline cut to " + a + "; ";
            }
        }
        if (!saw_tool_deadline) problem += "no tool deadline set; ";
        report("codex_launch", admin ? "admin launch" : "walled launch", problem);
    }
}

// ---- held_turn: end to end through DriverSessionManager, the harness call never answered.
Status pass_through_wall(const SessionConfig&, const HarnessLaunchOptions&, std::vector<std::string>&,
                         std::vector<int>&) {
    return Status::ok();
}

struct TempDir {
    fs::path path;
    explicit TempDir(const std::string& tag) {
        path = fs::temp_directory_path() / ("nexus-v1p-row05-" + tag + "-" + std::to_string(std::rand()));
        fs::create_directories(path / "home");
        fs::create_directories(path / "work");
    }
    ~TempDir() {
        std::error_code ec;
        fs::remove_all(path, ec);
    }
};

void held_turn(const JsonValue& fx) {
    const auto* cases = fx.get("held_turn") ? fx.get("held_turn")->as_array() : nullptr;
    if (!cases) return report("held_turn", "fixture", "section missing");
    // v2 sends these calls serially. Exercise the original unanswered initialize
    // and each later wait with only the preceding handshake replies supplied.
    auto scenarios = *cases;
    for (const auto& c : *cases) {
        if (str_or(c.get("harness")) != "codex") continue;
        for (const std::string wait : {"thread/start", "turn/start"}) {
            JsonValue variant = c;
            auto& fields = *variant.as_object_mut();
            fields["name"] = "codex: toolbox failure while waiting for " + wait;
            fields["wait"] = wait;
            auto& replies = *fields["reply_to"].as_object_mut();
            JsonValue init = JsonValue::object();
            (*init.as_object_mut())["result"] = JsonValue::object();
            replies["initialize"] = std::move(init);
            if (wait == "turn/start") {
                JsonValue thread = JsonValue::object();
                (*thread.as_object_mut())["id"] = "thr-root";
                JsonValue result = JsonValue::object();
                (*result.as_object_mut())["thread"] = std::move(thread);
                JsonValue answer = JsonValue::object();
                (*answer.as_object_mut())["result"] = std::move(result);
                replies["thread/start"] = std::move(answer);
            }
            scenarios.push_back(std::move(variant));
        }
    }
    int n = 0;
    for (const JsonValue& c : scenarios) {
        const std::string name = str_or(c.get("name"));
        const auto h = harness_from(str_or(c.get("harness")));
        if (!h) {
            report("held_turn", name, "unknown harness");
            continue;
        }
        const TempDir tmp("held" + std::to_string(n++));
        st::MemFs mem;
        std::unique_ptr<st::Store> store;
        if (!st::Store::open(mem, "r5", st::OpenOptions{}, store).is_ok()) {
            report("held_turn", name, "store did not open");
            continue;
        }
        const JsonValue* reply_to = c.get("reply_to");
        const bool codex = *h == Harness::Codex;
        const std::string wait = str_or(c.get("wait"), "initialize");
        const bool booting = codex && wait != "turn/start";
        std::string last_request;
        MockProcessHost host([reply_to, &last_request](std::string_view line) -> std::vector<std::string> {
            JsonValue req;
            if (!parse_json(line, req).is_ok()) return {};
            const auto method = req.get_str("method");
            const JsonValue* id = req.get("id");
            if (!method || !id) return {};
            last_request = *method;
            if (!reply_to || !reply_to->get(*method)) return {};
            JsonValue answer = *reply_to->get(*method);
            (*answer.as_object_mut())["jsonrpc"] = "2.0";
            (*answer.as_object_mut())["id"] = *id;
            return {answer.dump()};
        });
        std::unique_ptr<DriverSessionManager> mgr;
        if (!DriverSessionManager::open(*store, host, "g-row05", tmp.path.string(), mgr).is_ok() || !mgr) {
            report("held_turn", name, "session manager did not open");
            continue;
        }
        mgr->set_wall_wrapper(pass_through_wall);
        SessionConfig cfg;
        cfg.session_id = "s-row05";
        cfg.ai_name = str_or(c.get("ai"));
        cfg.harness = *h;
        cfg.binary = "/nonexistent/harness";
        cfg.account_home = (tmp.path / "home").string();
        cfg.project_dir = (tmp.path / "work").string();
        cfg.include_project_tools = false;
        std::uint64_t turn = 0;
        if (!mgr->create_or_update_session(cfg).is_ok() ||
            !mgr->submit_prompt(cfg.session_id, "hello", &turn, false, 1000).is_ok() || (turn == 0) != codex) {
            report("held_turn", name, codex ? "prompt was not queued for startup" : "turn did not open");
            continue;
        }
        (void)mgr->poll_session(cfg.session_id, 0, 1001); // the answers the case gives, if any
        if (codex) {
            if (!booting) (void)mgr->poll_session(cfg.session_id, 0, 1002);
            const auto* before = mgr->session(cfg.session_id);
            if (!before || last_request != wait || (before->open_turn == 0) != booting ||
                (booting && (before->queue.size() != 1 || before->queue.front().text != "hello"))) {
                report("held_turn", name, "did not reach the expected pending call " + wait);
                continue;
            }
        }
        if (const auto* inject = c.get("inject") ? c.get("inject")->as_array() : nullptr) {
            for (const JsonValue& line : *inject) host.enqueue_stdout_all(line.dump());
        }
        if (const auto* chunks = c.get("inject_chunks") ? c.get("inject_chunks")->as_array() : nullptr) {
            for (const JsonValue& ch : *chunks) host.enqueue_stdout_all(agy_chunk_line(str_or(&ch)));
        }
        (void)mgr->poll_session(cfg.session_id, 0, 1003);
        (void)mgr->poll_session(cfg.session_id, 0, 1004);

        const SessionSnapshot* s = mgr->session(cfg.session_id);
        const std::string want = str_or(c.get("notice"));
        std::string problem;
        if (!s) {
            problem = "session gone";
        } else {
            bool notice = false;
            std::string notices, ai_text;
            for (const auto& it : s->transcript) {
                if (it.kind == SessionSnapshot::TranscriptItem::Kind::Notice) {
                    notices += "\"" + it.text + "\" ";
                    notice = notice || it.text == want;
                } else if (it.kind == SessionSnapshot::TranscriptItem::Kind::AiText) {
                    ai_text += it.text;
                }
            }
            ai_text += s->growing_text;
            if (s->open_turn != 0) problem += "turn still held open; ";
            if (!s->last_turn_errored) problem += "failure was not recorded; ";
            if (booting && (!s->driver_down || s->queue.size() != 1 || s->queue.front().text != "hello"))
                problem += "startup failure did not stop the driver and preserve the queued prompt; ";
            if (!notice) problem += "no tab notice \"" + want + "\" (notices: " + (notices.empty() ? "none" : notices) + "); ";
            if (!ai_text.empty()) problem += "shown as the AI's words: \"" + ai_text + "\"; ";
        }
        report("held_turn", name, problem);
    }
}

} // namespace

int main(int argc, char** argv) {
    const std::string path = argc > 1 ? argv[1] : ROW05_FIXTURE;
    std::ifstream in(path, std::ios::binary);
    std::stringstream buf;
    buf << in.rdbuf();
    JsonValue fx;
    if (!in || !parse_json(buf.str(), fx).is_ok() || !fx.is_object()) {
        std::fprintf(stderr, "cannot read fixture %s\n", path.c_str());
        return 2;
    }
    std::srand(static_cast<unsigned>(fs::file_size(path)));
    codex_startup_status(fx);
    other_harnesses_ignore(fx);
    antigravity_executor_error(fx);
    codex_launch(fx);
    held_turn(fx);
    std::printf("v1 parity row 5: %d passed, %d failed\n", g_pass, g_fail);
    return g_fail == 0 ? 0 : 1;
}

// What nexus writes to a Muse host, against what v1.0.80 writes (muse_host.cpp, muse_boot.h, adapters.cpp). Where the
// recorded Muse 1.4.25 sessions (drivers/rpc/fixtures, read here, never compiled) hold a request, nexus's own must have the
// same fields: initialize, initialized, session/start, view/subscribe, turn/start, turn/steer, turn/interrupt. The others
// (the account's checks, session/resume, setApprovalMode, setModel, subagent/list and close) are in no recording: their
// fields here are backends.py's and muse_account.py's. Mock processes; no real time, sockets or network.
#include "json.h"
#include "muse_answers.h"
#include "sessions.h"

#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <functional>
#include <memory>
#include <set>
#include <sstream>
#include <stdexcept>
#include <string>
#include <utility>
#include <vector>

namespace {

using namespace nexus::app::drivers;
namespace st = nexus::app::store;
namespace fs = std::filesystem;

#define CHECK(x)                                                               \
    do {                                                                       \
        if (!(x)) {                                                            \
            std::fprintf(stderr, "CHECK FAILED at line %d: %s\n", __LINE__, #x); \
            std::exit(1);                                                      \
        }                                                                      \
    } while (0)

// The test host rejects the selected frame before the mock accepts any bytes. The error text is the same in both cases.
class WriteEvidenceHost : public MockProcessHost {
public:
    bool use_evidence_handle = false;
    std::string reject_prompt;
    std::string reject_model;
    bool definitely_unwritten = false;
    bool throw_before_accept = false;
    std::function<void()> before_rejection;
    bool throw_after_accept = false;
    bool buffer_prompt_before_broken_pipe = false;
    bool saw_broken_pipe = false;
    unsigned refusals = 0;
    unsigned approval_writes = 0;

    Status spawn(const HarnessLaunchSpec& spec, const std::vector<int>& fds,
                 std::unique_ptr<ProcessHandle>& out) override {
        const Status started = MockProcessHost::spawn(spec, fds, out);
        if (started.is_ok() && use_evidence_handle) out = std::make_unique<Handle>(*this, std::move(out));
        return started;
    }

private:
    class Handle : public ProcessHandle {
    public:
        Handle(WriteEvidenceHost& host, std::unique_ptr<ProcessHandle> child) : host_(host), child_(std::move(child)) {}
        Status write_line(std::string_view line) override {
            // Count attempts before the closed mock pipe can reject them.
            JsonValue frame;
            CHECK(parse_json(line, frame).is_ok());
            if ((frame.get_u64("id") == 44 && frame.get("result")) || frame.get_str("method") == "approval/decide")
                ++host_.approval_writes;
            if (!host_.reject_model.empty()) {
                JsonValue request;
                CHECK(parse_json(line, request).is_ok());
                if (request.get_str("method") == "session/setModel") {
                    const auto* params = request.get("params");
                    const auto* model = params ? params->get("model") : nullptr;
                    if (model && model->get_str("modelId") == host_.reject_model) {
                        host_.reject_model.clear();
                        return Status::failed("driver stdin closed");
                    }
                }
            }
            return child_->write_line(line);
        }
        ProcessWriteResult write_line_with_evidence(std::string_view line) override {
            JsonValue request;
            CHECK(parse_json(line, request).is_ok());
            if (request.get_str("method") == "turn/start" &&
                std::exchange(host_.buffer_prompt_before_broken_pipe, false)) {
                buffered_prompt_ = true;
                return {Status::ok(), false, 1};
            }
            if (request.get_str("method") == "turn/start" && !host_.reject_prompt.empty()) {
                const auto* params = request.get("params");
                CHECK(params && params->get_str("displayText") == host_.reject_prompt);
                host_.reject_prompt.clear();
                ++host_.refusals;
                if (host_.before_rejection) host_.before_rejection();
                if (std::exchange(host_.throw_before_accept, false))
                    throw std::runtime_error("the transport threw before accepting the prompt");
                if (std::exchange(host_.throw_after_accept, false)) {
                    CHECK(child_->write_line_with_evidence(line).status.is_ok());
                    throw std::runtime_error("the transport threw after accepting the prompt");
                }
                return {Status::failed("synthetic write refusal"), host_.definitely_unwritten};
            }
            return child_->write_line_with_evidence(line);
        }
        bool stdin_written_through(std::uint64_t end) const override { return end == 0; }
        Status close_stdin() override { return child_->close_stdin(); }
        Status read_lines(int timeout, std::vector<std::string>& lines, bool& eof) override {
            // POSIX can accept the frame into its stdin buffer and fail a later flush.
            if (std::exchange(buffered_prompt_, false)) {
                host_.saw_broken_pipe = true;
                lines.clear();
                eof = false;
                return Status::failed("write to driver stdin failed: EPIPE (driver exited)");
            }
            return child_->read_lines(timeout, lines, eof);
        }
        ProcessExit poll_exit() override { return child_->poll_exit(); }
        Status terminate(bool force) override { return child_->terminate(force); }
        bool holds_pid() const override { return child_->holds_pid(); }
        std::int64_t pid() const override { return child_->pid(); }

    private:
        WriteEvidenceHost& host_;
        std::unique_ptr<ProcessHandle> child_;
        bool buffered_prompt_ = false;
    };
};

struct Rig {
    struct FixtureFs : st::MemFs {
        bool refuse_next_commit = false;
        st::Status ready_to_commit() override {
            // Like PosixFs when it cannot replenish its spare descriptors.
            if (std::exchange(refuse_next_commit, false)) return st::Status::refused("no spare descriptors");
            return st::Status::ok();
        }
    } mem;
    std::unique_ptr<st::Store> store;
    std::vector<JsonValue> written;
    std::string refuse;  // a method Muse refuses
    bool answers = true;
    bool throw_on_model_write = false;
    std::string open_answer;  // instead of muse_answers' session
    std::string roster;       // instead of an empty one
    WriteEvidenceHost host;
    std::unique_ptr<DriverSessionManager> mgr;
    std::uint64_t now = 1765000000000ULL;

    explicit Rig(const std::string& model = "", bool tools = false, bool write_evidence = false) {
        host.use_evidence_handle = write_evidence;
        host.ends_on_eof = true;
        host.set_reply_handler([this](std::string_view line) {
            JsonValue v;
            CHECK(parse_json(line, v).is_ok());
            written.push_back(v);
            const std::string method = v.get_str("method").value_or("");
            if (method == "session/setModel" && std::exchange(throw_on_model_write, false)) {
                throw std::runtime_error("model control write failed");
            }
            if (!answers || !v.get("id")) return std::vector<std::string>{};
            const std::string id = v.get("id")->dump();
            if (method == refuse)
                return std::vector<std::string>{R"({"jsonrpc":"2.0","id":)" + id +
                                                R"(,"error":{"code":-32602,"message":"not\n this"}})"};
            if (!open_answer.empty() && (method == "session/start" || method == "session/resume"))
                return std::vector<std::string>{muse_answers::result(id, open_answer)};
            if (!roster.empty() && method == "subagent/list")
                return std::vector<std::string>{muse_answers::result(id, roster)};
            return muse_answers::at_start(line, "root", "model-a");
        });
        open();
        SessionConfig cfg;
        cfg.session_id = "s";
        cfg.ai_name = "ada";
        cfg.harness = Harness::Muse;
        cfg.binary = "/bin/driver";
        static int made = 0;
        const fs::path home = fs::current_path() / "muse-host-homes" / std::to_string(++made);
        const fs::path project = home / "work";
        fs::create_directories(project);
        cfg.account_home = home.string();
        cfg.project_dir = project.string();
        cfg.model = model;
        cfg.include_project_tools = tools;
        CHECK(mgr->create_or_update_session(cfg).is_ok());
    }
    void open(std::uint64_t now_ms = 0) {
        CHECK(st::Store::open(mem, "muse-host", st::OpenOptions{}, store).is_ok());
        CHECK(DriverSessionManager::open(*store, host, "srv1", "/srv", mgr, {}, now_ms).is_ok());
        mgr->set_admin_authority([](const std::string&) { return true; });
        mgr->set_wall_wrapper([](const SessionConfig&, const HarnessLaunchOptions&,
                                 std::vector<std::string>& argv, std::vector<int>&) {
            argv.insert(argv.begin(), {"/test/wall-exec", "--"});
            return Status::ok();
        });
    }
    const SessionSnapshot& snap() const { return *mgr->session("s"); }
    void polls(int n = muse_answers::kStartPolls) {
        for (int i = 0; i < n; ++i) (void)mgr->poll_session("s", 0, now += 10);
    }
    void prompt(const char* text) { CHECK(mgr->submit_prompt("s", text, nullptr, false, now += 10).is_ok()); }
    void say(const std::string& line) {
        host.enqueue_stdout_all(line);
        polls(1);
    }
    std::vector<std::string> methods() const {
        std::vector<std::string> out;
        for (const auto& w : written) out.push_back(w.get_str("method").value_or("answer"));
        return out;
    }
    const JsonValue& last(const std::string& method) const {
        for (auto it = written.rbegin(); it != written.rend(); ++it) {
            if (it->get_str("method") == method) return *it;
        }
        std::fprintf(stderr, "%s was never written\n", method.c_str());
        std::exit(1);
    }
    std::size_t count(const std::string& method) const {
        std::size_t n = 0;
        for (const auto& w : written) n += w.get_str("method") == method ? 1 : 0;
        return n;
    }
    void choose(const char* model, const char* effort = "") {
        SessionConfig c = snap().config;
        c.model = model;
        c.effort = effort;
        CHECK(mgr->create_or_update_session(c).is_ok());
    }
};

std::set<std::string> fields(const JsonValue& request) {
    std::set<std::string> out;
    const JsonValue* params = request.get("params");
    if (const auto* o = params ? params->as_object() : nullptr) {
        for (const auto& [k, _] : *o) out.insert(k);
    }
    return out;
}

// A recorded session's requests to Muse, by method, the first of each.
std::vector<JsonValue> recorded(const char* name) {
    std::ifstream in(fs::path(NEXUS_RPC_FIXTURES) / name, std::ios::binary);
    std::stringstream text;
    text << in.rdbuf();
    JsonValue doc;
    CHECK(parse_json(text.str(), doc, std::size_t{8} << 20).is_ok());
    std::vector<JsonValue> out;
    for (const auto& row : *doc.get("wire")->as_array()) {
        const auto& r = *row.as_array();
        if (r.size() > 2 && r[1].as_string() && *r[1].as_string() == "out" && r[2].get_str("method")) out.push_back(r[2]);
    }
    CHECK(!out.empty());
    return out;
}

bool is_uuid7(const JsonValue& request) {
    const std::string id = request.get("params")->get_str("commandId").value_or("");
    return id.size() == 36 && id[8] == '-' && id[13] == '-' && id[14] == '7' && id[18] == '-' && id[23] == '-' &&
           id.compare(0, 13, "019af3a9-3000") != 0 && id[0] == '0' && id[1] == '1';
}

// v1 backends.py:2850-2912 and 3002-3020, and the recorded wire: the order, and each request's fields.
void the_start_and_the_first_turn_are_v1s() {
    Rig r;
    r.prompt("hello");
    r.polls();
    CHECK((r.methods() == std::vector<std::string>{"initialize", "initialized", "model/list", "account/read", "usage/refresh",
                                                   "session/start", "view/subscribe", "subagent/list", "turn/start"}));
    r.say(muse_answers::result(r.last("turn/start").get("id")->dump(), R"({"status":"accepted","turnId":"t1"})"));
    CHECK(r.mgr->steer_open_turn("s", "and this", true, nullptr, r.now += 10).is_ok());
    r.polls(1);
    CHECK(r.mgr->stop_open_turn("s").is_ok());

    std::set<std::string> met;
    std::vector<std::string> order;
    for (const char* file : {"muse-1.4.25-steer-late.json", "muse-1.4.25-subagent-interrupt-after-turn.json"}) {
        for (const auto& theirs : recorded(file)) {
            const std::string method = *theirs.get_str("method");
            if (method == "approval/decide" || !met.insert(method).second) continue;
            const JsonValue& ours = r.last(method);
            std::set<std::string> want = fields(theirs), got = fields(ours);
            if (method == "session/start") want.erase("config");          // the served tools: this session has none
            if (method == "turn/start") got.erase("displayText");         // v1's own, not the recording client's
            if (method == "turn/interrupt") got.erase("turnId");          // likewise (backends.py:3022-3026)
            if (want != got) std::fprintf(stderr, "%s: %s against %s\n", method.c_str(), ours.dump().c_str(), theirs.dump().c_str());
            CHECK(want == got);
        }
    }
    CHECK((met == std::set<std::string>{"initialize", "initialized", "session/start", "view/subscribe", "turn/start",
                                        "turn/steer", "turn/interrupt"}));
    CHECK(!r.written[1].get("id"));
    for (const char* method : {"session/start", "turn/start", "turn/steer", "turn/interrupt"}) CHECK(is_uuid7(r.last(method)));
    CHECK(r.last("session/start").get("params")->get_str("approvalMode") == "promptUnmatched");
    const fs::path room = fs::path(r.snap().config.account_home) / "room";
    CHECK(r.host.spawned_specs().size() == 1);
    CHECK(fs::path(r.host.spawned_specs().front().cwd) == room);
    CHECK(r.last("session/start").get("params")->get_str("workspaceRoot") == room.string());
    CHECK(r.last("view/subscribe").get("params")->get_str("after") == "v10:root:1");
    CHECK(r.last("turn/start").get("params")->get_str("displayText") == "hello");
    CHECK(r.last("turn/steer").get("params")->get_str("expectedTurnId") == "t1");
    CHECK(r.last("turn/interrupt").get("params")->get_str("turnId") == "t1");
}

// Each request waits for the answer to the one before, and the prompt for them all.
void nothing_is_asked_ahead() {
    Rig r;
    r.answers = false;
    r.prompt("hello");
    for (std::size_t asked = 1; asked <= 6; ++asked) {
        const std::size_t ids = [&] {
            std::size_t n = 0;
            for (const auto& w : r.written) n += w.get("id") ? 1 : 0;
            return n;
        }();
        // The models are asked for beside the account, as v1 does, and nothing waits for them.
        CHECK(ids == asked + (asked > 1 ? 1 : 0));
        CHECK(r.snap().open_turn == 0 && r.count("turn/start") == 0);
        r.polls(2);
        for (const auto& l : muse_answers::at_start(r.written.back().dump(), "root")) r.host.enqueue_stdout_all(l);
        r.polls(1);
    }
    CHECK(r.snap().open_turn != 0 && r.count("turn/start") == 1);
}

// v1 backends.py:2868-2911: a conversation resumed, with another approval mode, on another model, with sub-agents that a
// host left (fixtures and muse_sweep).
void a_resumed_conversation_is_settled() {
    Rig r("model-b");
    r.prompt("hello");
    r.polls();
    CHECK(r.last("session/start").get("params")->get_str("modelId") == "model-b");
    CHECK(r.count("session/setModel") == 1);  // the stand-in opened it on model-a
    CHECK(r.last("session/setModel").get("params")->get("model")->get_str("modelId") == "model-b");
    r.host.exit_all(0);
    r.polls(3);
    CHECK(!r.snap().driver_alive);
    r.written.clear();
    r.open_answer = R"({"session":{"sessionId":"root","modelId":"model-a","approvalMode":{"mode":"denyUnmatched"}},"viewCursor":"v:7"})";
    r.roster = R"({"subagents":[{"subagentId":"c1","controlStatus":"running"},{"subagentId":"c2","controlStatus":"resultReady"},)"
               R"({"subagentId":"c3","controlStatus":"recoveryPending"},{"subagentId":"c4","controlStatus":"closed"}]})";
    r.prompt("again");
    r.polls(12);
    CHECK((r.methods() == std::vector<std::string>{"initialize", "initialized", "model/list", "account/read", "usage/refresh",
                                                   "session/resume", "session/setApprovalMode", "session/setModel",
                                                   "view/subscribe", "subagent/list", "subagent/close", "subagent/close",
                                                   "turn/start"}));
    const JsonValue* resume = r.last("session/resume").get("params");
    CHECK((fields(r.last("session/resume")) ==
           std::set<std::string>{"commandId", "sessionId", "excludeItems", "missingInputAssets"}));
    CHECK(resume->get_bool("excludeItems") == true && resume->get_str("missingInputAssets") == "report");
    CHECK(r.last("session/setApprovalMode").get("params")->get_str("mode") == "promptUnmatched");
    CHECK(r.last("subagent/close").get("params")->get_str("subagentId") == "c3");
    CHECK((fields(r.last("subagent/close")) == std::set<std::string>{"commandId", "sessionId", "subagentId", "reason"}));
    for (const char* method : {"session/resume", "session/setApprovalMode", "session/setModel", "subagent/close"})
        CHECK(is_uuid7(r.last(method)));
}

// v1 backends.py:3010-3016: a model chosen since goes first, as a struct, and the prompt waits for its answer; an effort
// goes with the prompt, as reasoningEffort. Neither is ever a field of turn/start by v2's old names.
void a_model_and_an_effort_chosen_since_reach_muse() {
    Rig r("model-a");
    r.prompt("one");
    r.polls();
    CHECK(r.count("session/setModel") == 0);
    r.say(muse_answers::result(r.last("turn/start").get("id")->dump(), R"({"turnId":"t1"})"));
    r.say(R"({"jsonrpc":"2.0","method":"turn/completed","params":{"sessionId":"root","turnId":"t1","terminal":"completed"}})");
    r.choose("model-b", "high");
    r.answers = false;
    r.prompt("two");
    CHECK(r.written.back().get_str("method") == "session/setModel" && r.snap().open_turn == 2);
    CHECK(r.mgr->steer_open_turn("s", "and three", true, nullptr, r.now += 10).is_ok());
    r.polls(2);
    CHECK(r.written.back().get_str("method") == "session/setModel");
    r.say(muse_answers::result(r.written.back().get("id")->dump(), "{}"));
    const JsonValue start = r.last("turn/start");
    CHECK(start.get("params")->get_str("displayText") == "two" && start.get("params")->get_str("reasoningEffort") == "high");
    CHECK(!start.get("params")->get("model") && !start.get("params")->get("effort"));
    CHECK(r.written.back().get_str("method") == "turn/start");  // the steer names its turn, so it waits for the answer
    r.say(muse_answers::result(start.get("id")->dump(), R"({"turnId":"t2"})"));
    CHECK(r.written.back().get("params")->get_str("expectedTurnId") == "t2");
    r.say(R"({"jsonrpc":"2.0","method":"turn/completed","params":{"sessionId":"root","turnId":"t2","terminal":"completed"}})");
    r.prompt("four");
    CHECK(r.count("session/setModel") == 1);
}

// Stopped while it waits for the model's answer, the prompt never went, and the summary it carried is owed still.
void a_turn_not_begun_settles_no_summary() {
    Rig r("model-a");
    r.prompt("one");
    r.polls();
    r.say(muse_answers::result(r.last("turn/start").get("id")->dump(), R"({"turnId":"t1"})"));
    r.say(R"({"jsonrpc":"2.0","method":"turn/completed","params":{"sessionId":"root","turnId":"t1","terminal":"completed"}})");
    DriverSessionManager::Compacted done{};
    CHECK(r.mgr->compact_session("s", r.now += 10, done).is_ok() && done == DriverSessionManager::Compacted::Done);
    CHECK(r.mgr->start_driver("s").is_ok());
    r.polls();
    CHECK(r.snap().summary_owed);
    r.choose("model-b");
    r.answers = false;
    r.prompt("two");
    CHECK(r.written.back().get_str("method") == "session/setModel" && r.snap().open_turn != 0);
    CHECK(r.mgr->stop_open_turn("s").is_ok());
    r.say(muse_answers::result(r.written.back().get("id")->dump(), "{}"));
    CHECK(r.snap().open_turn == 0 && r.count("turn/start") == 1 && r.snap().summary_owed);
}

// A matched setModel error did not deliver the prompt. Keep it without retrying the rejected model on every poll.
void a_refused_model_keeps_the_prompt() {
    for (const bool peer : {false, true}) {
        Rig r("model-a");
        r.prompt("one");
        r.polls();
        r.say(muse_answers::result(r.last("turn/start").get("id")->dump(), R"({"turnId":"t1"})"));
        r.say(R"({"method":"turn/completed","params":{"sessionId":"root","turnId":"t1","terminal":"completed"}})");
        r.choose("model-b");
        r.refuse = "session/setModel";
        CHECK(r.mgr->submit_prompt("s", "two", nullptr, peer, r.now += 10).is_ok());
        CHECK(r.written.back().get_str("method") == "session/setModel" && r.count("turn/start") == 1);
        r.polls(2);
        CHECK(r.snap().open_turn == 0 && r.snap().last_turn_errored);
        CHECK(r.snap().last_error_message == "The harness refused session/setModel: not this");
        CHECK(r.snap().queue.size() == 1 && r.snap().queue.front().text == "two");
        CHECK(r.snap().queue.front().is_peer == peer);
        r.now += 300'000;
        r.polls(8);
        CHECK(r.count("session/setModel") == 1 && r.count("turn/start") == 1);

        r.choose("model-a");
        r.refuse.clear();
        r.prompt("three");
        r.polls(16);
        const JsonValue two = r.last("turn/start");
        CHECK(r.count("turn/start") == 2);
        const auto display = two.get("params")->get_str("displayText").value_or("");
        CHECK(display == "two" || (display.size() >= 5 && display.compare(display.size() - 5, 5, "\n\ntwo") == 0));
        r.say(muse_answers::result(two.get("id")->dump(), R"({"turnId":"t2"})"));
        r.say(R"({"method":"turn/completed","params":{"sessionId":"root","turnId":"t2","terminal":"completed"}})");
        CHECK(r.count("turn/start") == 3 && r.last("turn/start").get("params")->get_str("displayText") == "three");

        std::size_t shown = 0;
        for (const auto& item : r.snap().transcript) {
            if (item.kind == SessionSnapshot::TranscriptItem::Kind::UserPrompt && item.text == "two") {
                CHECK(item.peer == peer);
                ++shown;
            }
        }
        CHECK(shown == 1);
    }
}

// Another account of Muse's may have the model the one before refused: what was kept goes there, with nobody typing.
void a_kept_prompt_goes_on_the_new_account() {
    Rig r("model-a");
    r.prompt("one");
    r.polls();
    r.say(muse_answers::result(r.last("turn/start").get("id")->dump(), R"({"turnId":"t1"})"));
    r.say(R"({"method":"turn/completed","params":{"sessionId":"root","turnId":"t1","terminal":"completed"}})");
    r.choose("model-b");
    r.refuse = "session/setModel";
    r.prompt("two");
    r.polls(2);
    CHECK(r.snap().queue.size() == 1 && r.count("turn/start") == 1);
    r.refuse.clear();
    const auto was = r.snap().config;
    DriverSessionManager::AccountChange change;
    change.next = {"another", was.harness, was.binary, was.account_home, {}, {}, was.limited, was.api_billed};
    CHECK(r.mgr->set_account("s", std::move(change), r.now += 10).is_ok());
    r.polls(16);
    CHECK(r.snap().config.account == "another" && r.snap().queue.empty() && r.count("turn/start") == 2);
}

// The person stops the turn while it waits for the model: its prompt never goes, and the turn ends at the answer.
void a_stop_before_the_prompt_goes_ends_the_turn() {
    Rig r("model-a");
    r.prompt("one");
    r.polls();
    r.say(muse_answers::result(r.last("turn/start").get("id")->dump(), R"({"turnId":"t1"})"));
    r.say(R"({"jsonrpc":"2.0","method":"turn/completed","params":{"sessionId":"root","turnId":"t1","terminal":"completed"}})");
    r.choose("model-b");
    r.answers = false;
    r.prompt("two");
    CHECK(r.mgr->blank_slate("s").is_ok());
    CHECK(r.count("turn/interrupt") == 0);
    r.say(muse_answers::result(r.written.back().get("id")->dump(), "{}"));
    CHECK(r.snap().open_turn == 0 && !r.snap().last_turn_errored && r.count("turn/start") == 1);
}

// Another session on model A, idle, that has chosen model B; Muse answers nothing from now on.
void idle_with_a_new_model(Rig& r) {
    r.prompt("one");
    r.polls();
    r.say(muse_answers::result(r.last("turn/start").get("id")->dump(), R"({"turnId":"t1"})"));
    r.say(R"({"jsonrpc":"2.0","method":"turn/completed","params":{"sessionId":"root","turnId":"t1","terminal":"completed"}})");
    r.choose("model-b");
    r.answers = false;
}

// Staging the unwritten replacement at shutdown must recover exactly as a power cut does.
// The only child ended with the stopped host, so neither path owes a "go on".
void a_stopped_child_cannot_resume_an_unwritten_replacement() {
    for (bool power_cut : {true, false}) {
        Rig r("model-a");
        idle_with_a_new_model(r);
        r.say(R"({"method":"item/started","params":{"sessionId":"root","item":{"kind":"subagent","itemId":"child","controlStatus":"running"}}})");
        CHECK(r.snap().child_count == 1 && !r.snap().open_turn);
        CHECK(r.mgr->blank_slate("s").is_ok());
        CHECK(r.mgr->end_stop_by_person("s", r.now += 10).is_ok());
        r.prompt("replacement");
        CHECK(r.snap().child_count == 0 && r.count("initialize") == 2);     // it waits for the fresh host's start
        CHECK(r.count("turn/start") == 1 && r.snap().queue.size() == 1);

        if (power_cut) r.mem.kill();
        else r.mgr->shutdown();
        r.mgr.reset();
        r.store.reset();
        if (power_cut) r.mem.clean_reboot();
        r.open(r.now);
        CHECK(r.snap().queue.size() == 1 && r.snap().queue.front().text == "replacement");
        r.answers = true;
        r.polls(16);
        CHECK(r.count("turn/start") == 2);
        // A cold cut can prefix the prompt with RETURNED.
        const auto sent = r.last("turn/start").get("params")->get_str("displayText").value_or("");
        const std::string suffix = "\n\nreplacement";
        CHECK(sent == "replacement" || (sent.size() >= suffix.size() &&
              sent.compare(sent.size() - suffix.size(), suffix.size(), suffix) == 0));
    }
}

// A person's /restart cancels the pending prompt even when the store refuses
// its stop checkpoint. A later successful write must not revive that prompt.
void refused_restart_checkpoint_drops_the_deferred_person_prompt() {
    Rig r("model-a");
    idle_with_a_new_model(r);
    r.prompt("cancel this deferred opener");
    CHECK(r.written.back().get_str("method") == "session/setModel");
    CHECK(r.snap().deferred_person_prompt && r.snap().queue.empty() && r.count("turn/start") == 1);

    r.mem.refuse_next_commit = true;
    std::string answer;
    CHECK(r.mgr->restart_driver("s", r.now += 10, &answer).is_ok());
    CHECK(answer.find("no spare descriptors") != std::string::npos && !r.store->failed());
    CHECK(r.snap().stopped_by_person && !r.snap().open_turn && !r.snap().deferred_person_prompt);
    CHECK(r.snap().queue.empty());
    const auto record = r.store->get(DriverSessionManager::kSessionKind, "s");
    SessionSnapshot stored;
    CHECK(record && decode_session_record(st::ByteSpan(record->value), stored).is_ok());
    CHECK(stored.stopped_by_person && !stored.open_turn && !stored.deferred_person_prompt && stored.queue.empty());

    r.polls(1);  // reap the stopped host
    r.answers = true;
    r.prompt("replacement only");
    r.polls(16);
    CHECK(r.count("turn/start") == 2);
    CHECK(r.last("turn/start").dump().find("replacement only") != std::string::npos);
    r.say(muse_answers::result(r.last("turn/start").get("id")->dump(), R"({"turnId":"replacement"})"));
    r.say(R"({"method":"turn/completed","params":{"sessionId":"root","turnId":"replacement","terminal":"completed"}})");
    r.polls();
    CHECK(r.count("turn/start") == 2 && !r.snap().open_turn && r.snap().queue.empty());
}

// A driver-only exit while setModel is pending must return the original person prompt, not a recovery wake.
void a_driver_exit_returns_the_person_prompt_waiting_for_the_model() {
    Rig r("model-a");
    idle_with_a_new_model(r);
    const std::string first = "person opener not yet written";
    const std::string later = "person prompt already queued";
    r.prompt(first.c_str());
    CHECK(r.written.back().get_str("method") == "session/setModel");
    r.prompt(later.c_str());
    CHECK(r.count("turn/start") == 1);

    const auto old_pid = r.mgr->driver_pid("s");
    r.host.exit_all(1);
    r.polls(1);
    const auto record = r.store->get(DriverSessionManager::kSessionKind, "s");
    SessionSnapshot stored;
    CHECK(record && decode_session_record(st::ByteSpan(record->value), stored).is_ok());
    CHECK(stored.open_turn == 0 && stored.queue.size() == 2);
    CHECK(stored.queue.front().text == first && stored.queue.front().shown && !stored.queue.front().is_wake);
    CHECK(stored.queue.back().text == later && !stored.queue.back().shown);

    r.answers = true;
    r.polls(16);
    CHECK(r.mgr->driver_pid("s") > 0 && r.mgr->driver_pid("s") != old_pid);
    CHECK(r.count("turn/start") == 2);
    const auto first_sent = r.last("turn/start").get("params")->get_str("displayText").value_or("");
    const std::string suffix = "\n\n" + first;
    CHECK(first_sent == first ||
          (first_sent.size() >= suffix.size() &&
           first_sent.compare(first_sent.size() - suffix.size(), suffix.size(), suffix) == 0));

    for (const std::string id : {"after-exit-first", "after-exit-later"}) {
        r.say(muse_answers::result(r.last("turn/start").get("id")->dump(), R"({"turnId":")" + id + R"("})"));
        r.say(R"({"jsonrpc":"2.0","method":"turn/completed","params":{"sessionId":"root","turnId":")" + id +
              R"(","terminal":"completed"}})");
        CHECK(r.count("turn/start") == 3);
        CHECK(r.last("turn/start").get("params")->get_str("displayText") == later);
    }
    r.now += 130'000;
    r.polls(4);
    CHECK(r.count("turn/start") == 3 && r.snap().open_turn == 0 && r.snap().queue.empty());
}

// The model request alone does not hand Muse the prompt. Keep it through an ordered stop or a power cut.
void restart_keeps_the_prompt_waiting_for_the_model(bool power_cut) {
    const std::string first = "prompt waiting for the model";
    const std::string second = "prompt queued behind it";
    enum class Origin { waiting_person, already_written, waiting_peer };
    for (const Origin origin : {Origin::waiting_person, Origin::already_written, Origin::waiting_peer}) {
        const bool written_before_stop = origin == Origin::already_written;
        const bool peer = origin == Origin::waiting_peer;
        if (power_cut && peer) continue;  // Cold peer recovery uses the bus receipt, absent from this rig.
        Rig r("model-a");
        idle_with_a_new_model(r);
        CHECK(r.mgr->submit_prompt("s", first, nullptr, peer, r.now += 10).is_ok());
        CHECK(r.written.back().get_str("method") == "session/setModel");
        CHECK(r.snap().open_turn == 2 && r.count("turn/start") == 1);
        const std::string model_answer = muse_answers::result(r.written.back().get("id")->dump(), "{}");
        r.prompt(second.c_str());
        CHECK(r.snap().queue.size() == 1 && r.snap().queue.front().text == second);
        if (written_before_stop) {
            r.say(model_answer);
            CHECK(r.last("turn/start").get("params")->get_str("displayText") == first);
        }
        CHECK(r.count("turn/start") == (written_before_stop ? 2u : 1u));

        if (power_cut) {
            // No shutdown checkpoint can rescue the prompt from memory.
            r.mem.kill();
        } else {
            bool stopping = false;
            r.host.ends_on_eof = false;     // it has an answer to write first
            r.mgr->end_drivers([&] { return r.now; }, [&](int ms) {
                r.now += static_cast<std::uint64_t>(ms);
                if (stopping) return;
                stopping = true;
                if (!written_before_stop) r.host.enqueue_stdout_all(model_answer);
                r.host.exit_all(0);
            });
            CHECK(stopping && r.count("turn/start") == (written_before_stop ? 2u : 1u));
            r.mgr->shutdown();
        }
        r.mgr.reset();
        r.store.reset();
        if (power_cut) r.mem.clean_reboot();
        r.open(r.now);
        r.answers = true;

        // Complete each recovery or user turn so the following queued prompt can go.
        r.polls(16);
        CHECK(r.last("session/resume").get("params")->get_str("sessionId") == "root");
        for (int i = 0; i < 4 && r.snap().open_turn != 0; ++i) {
            const std::string turn = "resumed-" + std::to_string(i);
            r.say(muse_answers::result(r.last("turn/start").get("id")->dump(), R"({"turnId":")" + turn + R"("})"));
            r.say(R"({"method":"turn/completed","params":{"sessionId":"root","turnId":")" + turn +
                  R"(","terminal":"completed"}})");
        }
        CHECK(r.snap().open_turn == 0 && r.snap().queue.empty());

        std::vector<std::string> user_prompts;
        for (const auto& request : r.written) {
            if (request.get_str("method") != "turn/start") continue;
            const auto text = request.get("params")->get_str("displayText").value_or("");
            for (const auto& want : {first, second}) {
                // A RETURNED notice may prefix the original prompt on the wire.
                const std::string suffix = "\n\n" + want;
                if (text == want || (text.size() >= suffix.size() &&
                                     text.compare(text.size() - suffix.size(), suffix.size(), suffix) == 0)) {
                    user_prompts.push_back(want);
                }
            }
        }
        CHECK((user_prompts == std::vector<std::string>{first, second}));
        std::vector<std::string> shown_prompts;
        for (const auto& item : r.snap().transcript) {
            if (item.kind == SessionSnapshot::TranscriptItem::Kind::UserPrompt &&
                (item.text == first || item.text == second)) {
                CHECK(item.peer == (peer && item.text == first));
                shown_prompts.push_back(item.text);
            }
        }
        CHECK(shown_prompts == user_prompts);
    }
}

enum class RejectionRecovery { live_driver, cold_server, ambiguous_write };

void check_person_queue(const SessionSnapshot& snap, const std::string& first, const std::string& later) {
    CHECK(snap.queue.size() == 2);
    const auto& recovered = snap.queue.front();
    CHECK(recovered.text == first && !recovered.is_peer && !recovered.is_wake && recovered.shown && recovered.give == 0);
    CHECK(snap.queue.back().text == later);
}

void complete_resumed_turns(Rig& r) {
    r.answers = true;
    r.now += 120'000;
    r.polls(24);
    for (int i = 0; i < 4 && r.snap().open_turn != 0; ++i) {
        const auto& ask = r.last("turn/start");
        const std::string turn = "replacement-" + std::to_string(i);
        r.say(muse_answers::result(ask.get("id")->dump(), R"({"turnId":")" + turn + R"("})"));
        r.say(R"({"method":"turn/completed","params":{"sessionId":"root","turnId":")" + turn +
              R"(","terminal":"completed"}})");
    }
    CHECK(r.snap().open_turn == 0 && r.snap().queue.empty());
}

void imported_peer_waiting_for_the_model_survives_a_cut() {
    Rig r("model-a");
    const std::string peer = "imported peer with no v2 attempt";
    const std::string later = "person queued behind imported peer";
    auto saved = r.snap();
    saved.transcript.push_back({SessionSnapshot::TranscriptItem::Kind::UserPrompt, 1, peer, true});
    saved.next_turn = 2;
    saved.queue.push_back({"start on the old model", false, false});
    saved.queue.push_back({peer, true, false, true});
    saved.queue.push_back({later, false, false});
    CHECK(SessionRecords(*r.store).commit(saved).is_ok());
    r.mgr.reset();
    r.store.reset();
    r.open(r.now);
    r.polls(16);
    CHECK(r.count("turn/start") == 1 && r.snap().queue.size() == 2);
    r.say(muse_answers::result(r.last("turn/start").get("id")->dump(), R"({"turnId":"before-imported-peer"})"));
    r.choose("model-b");
    r.answers = false;
    r.say(R"({"method":"turn/completed","params":{"sessionId":"root","turnId":"before-imported-peer","terminal":"completed"}})");
    CHECK(r.count("turn/start") == 1 && r.written.back().get_str("method") == "session/setModel");
    CHECK(r.snap().open_turn_is_peer && r.snap().queue.size() == 1);
    CHECK(r.snap().unwritten_turn_gives.empty() && r.snap().turn_gives.empty());

    r.mem.kill();
    r.mgr.reset();
    r.store.reset();
    r.mem.clean_reboot();
    r.open(r.now);
    CHECK(r.snap().queue.size() == 2);
    const auto& restored = r.snap().queue.front();
    CHECK(restored.text == peer && restored.is_peer && restored.shown && restored.give == 0 && restored.replay_order == 0);
    CHECK(r.snap().queue.back().text == later);
    CHECK(r.mgr->cut_gives("s").empty() && r.mgr->unwritten_cut_gives("s").empty());
    complete_resumed_turns(r);
    std::vector<std::string> arrived;
    for (const auto& request : r.written) {
        if (request.get_str("method") != "turn/start") continue;
        const auto text = request.get("params")->get_str("displayText").value_or("");
        for (const auto& body : {peer, later}) {
            if (text.size() >= body.size() && text.compare(text.size() - body.size(), body.size(), body) == 0)
                arrived.push_back(body);
        }
    }
    CHECK((arrived == std::vector<std::string>{peer, later}));
    std::size_t displayed = 0;
    for (const auto& item : r.snap().transcript) {
        if (item.text == peer) {
            CHECK(item.kind == SessionSnapshot::TranscriptItem::Kind::UserPrompt && item.peer);
            ++displayed;
        }
    }
    CHECK(displayed == 1);
}

void check_person_prompts(Rig& r, const std::string& first, const std::string& later, bool expect_retry) {
    std::vector<std::string> accepted;
    for (const auto& request : r.written) {
        if (request.get_str("method") != "turn/start") continue;
        const auto text = request.get("params")->get_str("displayText").value_or("");
        for (const auto& wanted : {first, later}) {
            const std::string suffix = "\n\n" + wanted;
            if (text == wanted || (text.size() >= suffix.size() &&
                                   text.compare(text.size() - suffix.size(), suffix.size(), suffix) == 0)) {
                accepted.push_back(wanted);
            }
        }
    }
    const std::vector<std::string> expected = expect_retry ? std::vector<std::string>{first, later}
                                                           : std::vector<std::string>{later};
    CHECK(accepted == expected);
    std::vector<std::string> shown;
    for (const auto& entry : r.snap().transcript) {
        if (entry.kind != SessionSnapshot::TranscriptItem::Kind::UserPrompt ||
            (entry.text != first && entry.text != later)) continue;
        CHECK(!entry.peer);
        shown.push_back(entry.text);
    }
    CHECK((shown == std::vector<std::string>{first, later}));
}

unsigned delivery_warnings(Rig& r, std::uint64_t turn) {
    unsigned warnings = 0;
    for (const auto& entry : r.snap().transcript) {
        if (entry.turn == turn && entry.kind == SessionSnapshot::TranscriptItem::Kind::Notice &&
            entry.text.find("could not confirm delivery") != std::string::npos)
            ++warnings;
    }
    return warnings;
}

void a_written_unanswered_prompt_warns_only_after_a_power_cut() {
    constexpr auto prompt = "normally written before the server stops";
    for (const bool power_cut : {true, false}) {
        Rig r("model-a");
        r.prompt(prompt);
        r.polls();
        const auto turn = r.snap().open_turn;
        CHECK(turn != 0 && !r.snap().turn_answered && r.count("turn/start") == 1);

        if (power_cut) {
            r.mem.kill();
        } else {
            unsigned reports = 0;
            r.mgr->set_driver_log([&](std::string_view line) {
                if (line.find("stopped before the driver answered") != std::string_view::npos) {
                    ++reports;
                    CHECK(line.find(prompt) == std::string_view::npos);
                }
            });
            r.mgr->end_drivers([&] { return r.now; }, [&](int ms) {
                r.now += static_cast<std::uint64_t>(ms);
                r.host.exit_all(0);  // Muse closes cleanly without answering the turn.
            });
            r.mgr->shutdown();
            CHECK(reports == 1);
            r.mgr->set_driver_log({});
        }
        r.mgr.reset();
        r.store.reset();
        if (power_cut) r.mem.clean_reboot();
        r.open(r.now);
        CHECK(delivery_warnings(r, turn) == (power_cut ? 1u : 0u));
        CHECK(r.snap().open_turn == 0 && r.count("turn/start") == 1);
        for (const auto& queued : r.snap().queue) CHECK(queued.text != prompt);
    }
}

void a_lost_buffered_prompt_keeps_its_warning_at_orderly_stop() {
    Rig r("model-a", false, true);
    CHECK(r.mgr->start_driver("s").is_ok());
    r.polls();
    CHECK(!r.mgr->driver_not_ready("s"));

    constexpr auto prompt = "accepted into a buffer that never reached Muse";
    r.host.buffer_prompt_before_broken_pipe = true;
    r.prompt(prompt);
    const auto turn = r.snap().open_turn;
    CHECK(turn != 0 && r.snap().deferred_write_turn == turn);
    CHECK(!r.host.buffer_prompt_before_broken_pipe && r.count("turn/start") == 0);

    // The transport reports the failure before shutdown begins. No later read repeats the error.
    r.polls(1);
    CHECK(r.host.saw_broken_pipe);
    r.mgr->end_drivers([&] { return r.now; }, [&](int ms) {
        r.now += static_cast<std::uint64_t>(ms);
        r.host.exit_all(0);
    });
    r.mgr->shutdown();
    r.mgr.reset();
    r.store.reset();
    r.open(r.now);
    CHECK(delivery_warnings(r, turn) == 1);
    CHECK(r.count("turn/start") == 0);
    for (const auto& queued : r.snap().queue) CHECK(queued.text != prompt);
}

void a_cut_before_an_immediate_person_write_warns_once() {
    Rig r("model-a", false, true);
    r.prompt("one");
    r.polls();
    r.say(muse_answers::result(r.last("turn/start").get("id")->dump(), R"({"turnId":"t1"})"));
    r.say(R"({"jsonrpc":"2.0","method":"turn/completed","params":{"sessionId":"root","turnId":"t1","terminal":"completed"}})");
    CHECK(r.snap().open_turn == 0 && r.count("turn/start") == 1);

    const std::string prompt = "person prompt at the commit boundary";
    const auto turn = r.snap().next_turn;
    r.host.reject_prompt = prompt;
    r.host.throw_before_accept = true;
    // The turn transaction has returned, and the host has yet to accept the frame.
    // Keep exactly this disk image even if the mock unwinds through a later error checkpoint.
    r.host.before_rejection = [&] { r.mem.kill(); };
    (void)r.mgr->submit_prompt("s", prompt, nullptr, false, r.now += 10);
    CHECK(r.host.refusals == 1 && r.count("turn/start") == 1);
    r.host.before_rejection = {};

    for (int reboot = 0; reboot < 2; ++reboot) {
        r.mem.kill();
        r.mgr.reset();
        r.store.reset();
        r.mem.clean_reboot();
        r.open(r.now);
        CHECK(delivery_warnings(r, turn) == 1);
        unsigned shown = 0;
        for (const auto& entry : r.snap().transcript) {
            if (entry.kind == SessionSnapshot::TranscriptItem::Kind::UserPrompt && entry.text == prompt)
                ++shown;
        }
        CHECK(shown == 1 && r.snap().open_turn == 0);
        for (const auto& queued : r.snap().queue) CHECK(queued.text != prompt);
    }
}

void a_tool_confirms_only_the_turn_that_started_it(bool current_turn) {
    Rig r("model-a");
    r.prompt("use a tool before replying");
    r.polls();
    const auto turn = r.snap().open_turn;
    CHECK(turn != 0 && r.snap().deferred_write_turn == turn);
    if (!current_turn) {
        r.say(R"({"jsonrpc":"2.0","method":"turn/started","params":{"sessionId":"root","turnId":"older"}})");
        r.say(R"({"jsonrpc":"2.0","method":"item/started","params":{"sessionId":"root","item":{"turnId":"older","itemId":"tool1","kind":"toolCall","tool":"project_shell","status":"inProgress"}}})");
    }
    r.say(muse_answers::result(r.last("turn/start").get("id")->dump(), R"({"turnId":"t1"})"));
    if (current_turn) {
        r.say(R"({"jsonrpc":"2.0","method":"item/started","params":{"sessionId":"root","item":{"turnId":"t1","itemId":"tool1","kind":"toolCall","tool":"project_shell","status":"inProgress"}}})");
    }
    CHECK(r.snap().open_turn == turn && r.snap().growing_text.empty());

    r.mem.kill();
    r.mgr.reset();
    r.store.reset();
    r.mem.clean_reboot();
    r.open(r.now);
    CHECK(r.snap().open_turn == 0 && delivery_warnings(r, turn) == (current_turn ? 0u : 1u));
}

void a_refused_answer_checkpoint_keeps_the_buffered_completion() {
    Rig r("model-a");
    r.prompt("use a tool and finish");
    r.polls();
    r.say(muse_answers::result(r.last("turn/start").get("id")->dump(), R"({"turnId":"t1"})"));
    CHECK(r.snap().open_turn != 0);
    r.host.enqueue_stdout_all(R"({"jsonrpc":"2.0","method":"item/started","params":{"sessionId":"root","item":{"turnId":"t1","itemId":"tool1","kind":"toolCall","tool":"project_shell","status":"inProgress"}}})");
    r.host.enqueue_stdout_all(R"({"jsonrpc":"2.0","method":"turn/completed","params":{"sessionId":"root","turnId":"t1","terminal":"completed"}})");
    r.mem.refuse_next_commit = true;
    CHECK(r.mgr->poll_session("s", 0, r.now += 10).is_ok());
    CHECK(!r.mem.refuse_next_commit && r.snap().open_turn == 0);
}

void a_refused_own_turn_open_keeps_the_reply_and_completion() {
    constexpr std::string_view reply = "Muse finished in the same read.";
    for (const bool refuse_adoption : {false, true}) {
        Rig r("model-a");
        CHECK(r.mgr->start_driver("s").is_ok());
        r.polls();
        CHECK(r.snap().durable_live && r.snap().open_turn == 0);
        const auto turn = r.snap().next_turn;
        const auto pid = r.mgr->driver_pid("s");

        r.host.enqueue_stdout_all(
            R"({"jsonrpc":"2.0","method":"turn/started","params":{"sessionId":"root","turnId":"own"}})");
        r.host.enqueue_stdout_all(
            R"({"jsonrpc":"2.0","method":"item/completed","params":{"sessionId":"root","item":{"turnId":"own","itemId":"reply1","kind":"agentMessage","status":"completed","text":"Muse finished in the same read."}}})");
        r.host.enqueue_stdout_all(
            R"({"jsonrpc":"2.0","method":"turn/completed","params":{"sessionId":"root","turnId":"own","terminal":"completed"}})");
        r.mem.refuse_next_commit = refuse_adoption;
        r.polls(1);
        CHECK(!r.mem.refuse_next_commit && !r.store->failed());

        // No more stdout arrives. The original read must supply the reply and terminal event.
        r.polls(3);
        unsigned copies = 0;
        for (const auto& entry : r.snap().transcript) {
            if (entry.kind != SessionSnapshot::TranscriptItem::Kind::AiText || entry.text != reply) continue;
            CHECK(entry.turn == turn);
            ++copies;
        }
        CHECK(copies == 1);
        CHECK(r.snap().open_turn == 0 && r.snap().next_turn == turn + 1 && !r.snap().wake_pending);
        CHECK(r.mgr->driver_pid("s") == pid && r.count("turn/start") == 0);
    }
}

void a_refused_ended_work_confirmation_keeps_the_reply() {
    Rig r("model-a");
    CHECK(r.mgr->start_driver("s").is_ok());
    r.polls();
    CHECK(r.snap().durable_live && r.snap().open_turn == 0);

    // A live idle driver lost to a power cut supplies the replacement's ended-work notice.
    r.mem.kill();
    r.mgr.reset();
    r.store.reset();
    r.mem.clean_reboot();
    r.open(r.now);
    CHECK(!r.snap().ended.empty() && r.snap().ended.turn == 0);

    r.prompt("use a tool and reply after reopening");
    r.polls();
    const auto turn = r.snap().open_turn;
    CHECK(turn != 0 && r.snap().ended.turn == turn && r.snap().deferred_write_turn == turn);
    r.say(muse_answers::result(r.last("turn/start").get("id")->dump(), R"({"turnId":"t1"})"));
    r.say(R"({"method":"item/started","params":{"sessionId":"root","item":{"turnId":"t1","itemId":"tool1","kind":"toolCall","tool":"project_shell","status":"inProgress"}}})");
    // The tool has already committed delivery evidence. The next commit confirms ended work.
    CHECK(r.snap().turn_answered && r.snap().ended.turn == turn);

    r.host.enqueue_stdout_all(
        R"({"method":"item/completed","params":{"sessionId":"root","item":{"turnId":"t1","itemId":"reply1","kind":"agentMessage","text":"Words already read from the driver."}}})");
    r.host.enqueue_stdout_all(
        R"({"method":"turn/completed","params":{"sessionId":"root","turnId":"t1","terminal":"completed"}})");
    r.mem.refuse_next_commit = true;
    r.polls(3);
    CHECK(!r.mem.refuse_next_commit && !r.store->failed());
    unsigned copies = 0;
    for (const auto& entry : r.snap().transcript) {
        if (entry.turn == turn && entry.text == "Words already read from the driver.") ++copies;
    }
    CHECK(copies == 1);
    CHECK(r.snap().open_turn == 0);
}

void a_rejected_first_write_keeps_only_proven_unwritten_person_input() {
    const std::string first = "acknowledged before the rejected write";
    const std::string later = "later prompt after rejected write";
    for (const auto mode : {RejectionRecovery::live_driver, RejectionRecovery::cold_server,
                            RejectionRecovery::ambiguous_write}) {
        const bool known = mode != RejectionRecovery::ambiguous_write;
        Rig r("model-a", false, true);
        idle_with_a_new_model(r);
        r.prompt(first.c_str());
        CHECK(r.snap().open_turn == 2 && r.count("turn/start") == 1);
        CHECK(r.written.back().get_str("method") == "session/setModel");
        const auto model_reply = muse_answers::result(r.written.back().get("id")->dump(), "{}");
        r.prompt(later.c_str());
        r.host.reject_prompt = first;
        r.host.definitely_unwritten = known;
        bool cut = false;
        if (mode == RejectionRecovery::cold_server) {
            r.mem.set_step_observer([&](const char* op, const std::string& path) {
                if (r.host.refusals == 0 || std::string_view(op) != "syncdir" || path != "muse-host") return;
                // Publish this checkpoint and refuse any later step, including destructor writes.
                cut = true;
                r.mem.kill();
            });
        }
        const auto pid = r.mgr->driver_pid("s");
        r.say(model_reply);
        r.mem.set_step_observer({});
        CHECK(r.host.refusals == 1 && r.count("turn/start") == 1);
        if (mode == RejectionRecovery::cold_server) {
            CHECK(cut);
            r.mgr.reset();
            r.store.reset();
            r.mem.clean_reboot();
            r.open(r.now);
        }
        if (known) {
            CHECK(r.mgr->driver_pid("s") != pid && r.snap().open_turn == 0);
            check_person_queue(r.snap(), first, later);
        }
        complete_resumed_turns(r);
        CHECK(r.mgr->driver_pid("s") != pid);
        check_person_prompts(r, first, later, known);
        CHECK(delivery_warnings(r, 2) == (known ? 0u : 1u));
    }
}

constexpr const char* kApprovalRequest = R"({"jsonrpc":"2.0","id":44,"method":"approval/request","params":{"sessionId":"root","approvalId":"a1","toolName":"mcp__nexus__x","subject":{"kind":"tool","toolName":"mcp__nexus__x"},"availableChoices":[{"choiceId":"allow_once","decision":"approved","scope":"once"},{"choiceId":"abort","decision":"abort","scope":"once"}],"currentRequirementId":{"approvalId":"a1","sourceIndex":0}}})";

// A model answer and an approval can arrive in the same read. A thrown
// prompt write retires the driver before that second line is processed.
void a_retiring_host_gets_no_approval_reply() {
    for (bool chunk : {false, true}) {
        for (bool retire : {false, true}) {
            Rig r("model-a", false, true);
            idle_with_a_new_model(r);
            r.prompt("change model before this prompt");
            const auto reply = muse_answers::result(r.last("session/setModel").get("id")->dump(), "{}");
            if (retire) {
                r.host.reject_prompt = "change model before this prompt";
                r.host.throw_after_accept = true;
            }
            if (chunk) {
                proto::LineReader reader(proto::kMaxLineBytes);
                CHECK(r.mgr->feed_raw_chunk("s", reader, reply + "\n" + kApprovalRequest + "\n", r.now += 10).is_ok());
            } else {
                r.host.enqueue_stdout_all(reply);
                r.say(kApprovalRequest);
            }
            CHECK(r.host.refusals == (retire ? 1u : 0u));
            CHECK(r.host.approval_writes == (retire ? 0u : 2u));
        }
    }
}

void a_throw_after_the_deferred_prompt_write_retires_the_host() {
    const std::string first = "accepted before the transport threw";
    const std::string later = "queued after the throwing prompt";
    for (const bool power_cut : {false, true}) {
        Rig r("model-a", false, true);
        idle_with_a_new_model(r);
        r.prompt(first.c_str());
        CHECK(r.written.back().get_str("method") == "session/setModel");
        const auto reply = muse_answers::result(r.written.back().get("id")->dump(), "{}");
        r.prompt(later.c_str());
        r.host.reject_prompt = first;
        r.host.throw_after_accept = true;
        const auto old_pid = r.mgr->driver_pid("s");

        r.say(reply);
        CHECK(r.host.refusals == 1 && r.count("turn/start") == 2);
        CHECK(!r.snap().deferred_person_prompt);
        if (power_cut) {
            r.mem.kill();
            r.mgr.reset();
            r.store.reset();
            r.mem.clean_reboot();
            r.open(r.now);
        }
        complete_resumed_turns(r);
        CHECK(r.mgr->driver_pid("s") != old_pid);
        CHECK(r.snap().open_turn == 0 && r.snap().queue.empty());
        check_person_prompts(r, first, later, true);
    }
}

void a_deferred_prompt_throw_warns_the_person_without_a_server_restart() {
    Rig r("model-a", false, true);
    idle_with_a_new_model(r);
    const std::string first = "prompt whose delivery is uncertain";
    const std::string later = "next prompt after the lost connection";
    r.prompt(first.c_str());
    const auto turn = r.snap().open_turn;
    CHECK(r.written.back().get_str("method") == "session/setModel");
    const auto reply = muse_answers::result(r.written.back().get("id")->dump(), "{}");
    const auto pid = r.mgr->driver_pid("s");
    r.prompt(later.c_str());
    r.host.reject_prompt = first;
    // Only the fixture knows the write never reached the child. The manager sees an exception.
    r.host.throw_before_accept = true;
    r.say(reply);
    CHECK(r.host.refusals == 1 && r.count("turn/start") == 1);
    complete_resumed_turns(r);
    CHECK(r.mgr->driver_pid("s") != pid);
    check_person_prompts(r, first, later, false);
    CHECK(delivery_warnings(r, turn) == 1);
}

void a_throw_during_model_selection_keeps_the_timer() {
    const std::string timer = "self timer waiting for settings";
    const BusGive give{19, 74, false};
    for (bool second : {false, true}) {
        Rig r("model-a");
        idle_with_a_new_model(r);
        const auto pid = r.mgr->driver_pid("s");
        r.throw_on_model_write = !second;
        CHECK(r.mgr->submit_bus_prompt("s", timer, give).is_ok());
        if (second) {
            const auto first_reply = muse_answers::result(r.last("session/setModel").get("id")->dump(), "{}");
            CHECK(r.mgr->set_model_or_effort("s", true, "model-c").is_ok());
            r.throw_on_model_write = true;
            r.say(first_reply);
        }
        CHECK(!r.throw_on_model_write && r.count("turn/start") == 1);
        const auto record = r.store->get(DriverSessionManager::kSessionKind, "s");
        SessionSnapshot saved;
        CHECK(record && decode_session_record(st::ByteSpan(record->value), saved).is_ok());
        CHECK(saved.open_turn == 0 && !saved.go_on_owed && saved.queue.size() == 1);
        const auto& pending = saved.queue.front();
        CHECK(pending.text == timer && pending.timer_only && pending.shown && pending.give == 0);
        const auto receipt = r.mgr->bus_given(give.bus_session);
        CHECK(receipt.attempt == give.attempt && receipt.as == BusGivenAs::Queued);
        complete_resumed_turns(r);
        CHECK(r.mgr->driver_pid("s") != pid && r.count("turn/start") == 2);
        CHECK(r.last("turn/start").get("params")->get_str("displayText").value_or("").find(timer) != std::string::npos);
    }
}

void a_rejected_first_write_keeps_only_a_proven_unwritten_timer() {
    const std::string timer = "timer waiting for its first write";
    const BusGive give{19, 71, false};
    for (const bool known : {false, true}) {
        Rig r("model-a", false, true);
        idle_with_a_new_model(r);
        CHECK(r.mgr->submit_bus_prompt("s", timer, give).is_ok());
        CHECK(r.written.back().get_str("method") == "session/setModel");
        const auto model_reply = muse_answers::result(r.written.back().get("id")->dump(), "{}");
        r.host.reject_prompt = timer;
        r.host.definitely_unwritten = known;
        r.say(model_reply);
        CHECK(r.host.refusals == 1);
        if (known) {
            CHECK(r.snap().open_turn == 0 && r.snap().queue.size() == 1);
            const auto& pending = r.snap().queue.front();
            CHECK(pending.text == timer && pending.timer_only && pending.give == 0);
        }
        complete_resumed_turns(r);
        CHECK(r.mgr->bus_given(give.bus_session).attempt == give.attempt);
        CHECK(r.snap().turn_gives.empty() && r.snap().unwritten_turn_gives.empty());
        int sends = 0;
        for (const auto& request : r.written) {
            if (request.get_str("method") != "turn/start") continue;
            if (request.get("params")->get_str("displayText").value_or("").find(timer) != std::string::npos) ++sends;
        }
        CHECK(sends == (known ? 1 : 0));
    }
}

void a_cut_before_an_accepted_timer_write_warns_without_replay() {
    Rig r("model-a", false, true);
    idle_with_a_new_model(r);
    const std::string timer = "self timer cut at its first write";
    const BusGive give{19, 75, false};
    CHECK(r.mgr->submit_bus_prompt("s", timer, give).is_ok());
    const auto turn = r.snap().open_turn;
    const auto receipt = r.mgr->bus_given(give.bus_session);
    CHECK(turn != 0 && receipt.attempt == give.attempt && receipt.as == BusGivenAs::Queued);
    CHECK(r.written.back().get_str("method") == "session/setModel");
    const auto model_reply = muse_answers::result(r.written.back().get("id")->dump(), "{}");

    // The timer is already owned. Freeze its first-write intent immediately before Muse gets bytes.
    r.host.reject_prompt = timer;
    r.host.throw_before_accept = true;
    r.host.before_rejection = [&] { r.mem.kill(); };
    r.say(model_reply);
    CHECK(r.host.refusals == 1 && r.count("turn/start") == 1);
    r.host.before_rejection = {};

    constexpr std::string_view timer_warning = "could not confirm delivery of a scheduled self-wake";
    for (int reboot = 0; reboot < 2; ++reboot) {
        r.mem.kill();
        r.mgr.reset();
        r.store.reset();
        r.mem.clean_reboot();
        r.open(r.now);
        CHECK(r.snap().open_turn == 0 && delivery_warnings(r, turn) == 1);
        CHECK(r.snap().last_return_notice.find(timer_warning) != std::string::npos);
        bool shown = false;
        for (const auto& entry : r.snap().transcript) {
            if (entry.turn == turn && entry.kind == SessionSnapshot::TranscriptItem::Kind::Notice &&
                entry.text.find(timer_warning) != std::string::npos) shown = true;
        }
        CHECK(shown);
        for (const auto& queued : r.snap().queue) CHECK(queued.text != timer);
    }
    complete_resumed_turns(r);
    unsigned told = 0;
    for (const auto& frame : r.written) {
        if (frame.get_str("method") != "turn/start") continue;
        const auto text = frame.get("params")->get_str("displayText").value_or("");
        CHECK(text.find(timer) == std::string::npos);
        if (text.find(timer_warning) != std::string::npos) ++told;
    }
    CHECK(told == 1);
}

void a_lost_buffered_timer_keeps_its_warning_at_orderly_stop() {
    Rig r("model-a", false, true);
    idle_with_a_new_model(r);
    const std::string timer = "self timer left in the driver input buffer";
    const BusGive give{19, 76, false};
    CHECK(r.mgr->submit_bus_prompt("s", timer, give).is_ok());
    const auto turn = r.snap().open_turn;
    const auto receipt = r.mgr->bus_given(give.bus_session);
    CHECK(turn != 0 && receipt.attempt == give.attempt && receipt.as == BusGivenAs::Queued);
    CHECK(r.written.back().get_str("method") == "session/setModel");

    r.host.buffer_prompt_before_broken_pipe = true;
    r.say(muse_answers::result(r.written.back().get("id")->dump(), "{}"));
    CHECK(!r.host.buffer_prompt_before_broken_pipe && r.count("turn/start") == 1);
    CHECK(r.snap().open_turn == turn && r.snap().deferred_write_turn == turn &&
          r.snap().deferred_write_is_self_timer);
    // Only the later flush discovers that the driver never saw the frame.
    r.polls(1);
    CHECK(r.host.saw_broken_pipe);

    r.mgr->end_drivers([&] { return r.now; }, [&](int ms) {
        r.now += static_cast<std::uint64_t>(ms);
        r.host.exit_all(0);
    });
    r.mgr->shutdown();
    r.mgr.reset();
    r.store.reset();
    r.open(r.now);
    CHECK(r.snap().open_turn == 0 && delivery_warnings(r, turn) == 1);
    CHECK(r.snap().last_return_notice.find("could not confirm delivery of a scheduled self-wake") != std::string::npos);
    CHECK(r.count("turn/start") == 1);
    for (const auto& queued : r.snap().queue) CHECK(queued.text != timer);
}

// A silent model call times out after 45 s. The replacement host gets the accepted prompt before later work.
void a_model_timeout_returns_the_persons_prompt_once() {
    Rig r("model-a");
    idle_with_a_new_model(r);
    const auto pid = r.mgr->driver_pid("s");
    const auto hosts = r.host.spawned_specs().size();
    const std::string first = "accepted before model timeout";
    const std::string later = "queued behind model timeout";
    r.prompt(first.c_str());
    const auto deadline = r.now + 45'000;
    CHECK(r.written.back().get_str("method") == "session/setModel");
    const auto late_answer = muse_answers::result(r.written.back().get("id")->dump(), "{}");
    r.prompt(later.c_str());

    r.now = deadline - 1;
    CHECK(r.mgr->poll_session("s", 0, r.now).is_ok());
    CHECK(r.snap().open_turn == 2 && r.count("turn/start") == 1);
    r.now = deadline;
    CHECK(r.mgr->poll_session("s", 0, r.now).is_ok());
    CHECK(r.snap().open_turn == 0 && r.snap().driver_down && r.count("turn/start") == 1);
    CHECK(r.snap().last_error_message.find("no answer to session/setModel within 45 s") != std::string::npos);
    const auto record = r.store->get(DriverSessionManager::kSessionKind, "s");
    SessionSnapshot stored;
    CHECK(record && decode_session_record(st::ByteSpan(record->value), stored).is_ok());
    CHECK(stored.open_turn == 0 && stored.queue.size() == 2);
    const auto& returned = stored.queue.front();
    CHECK(returned.text == first && returned.shown && !returned.is_peer && !returned.is_wake && returned.give == 0);
    CHECK(stored.queue.back().text == later);

    // A late success of the timed-out call cannot send the prompt through the old host.
    r.say(late_answer);
    CHECK(r.host.spawned_specs().size() == hosts && r.count("turn/start") == 1);
    r.answers = true;
    r.now += 5'000;
    r.polls(16);
    CHECK(r.host.spawned_specs().size() == hosts + 1 && r.mgr->driver_pid("s") != pid);
    CHECK(r.count("turn/start") == 2);
    const auto sent_first = r.last("turn/start").get("params")->get_str("displayText").value_or("");
    const std::string suffix = "\n\n" + first;
    CHECK(sent_first == first || (sent_first.size() >= suffix.size() &&
                                 sent_first.compare(sent_first.size() - suffix.size(), suffix.size(), suffix) == 0));
    r.say(muse_answers::result(r.last("turn/start").get("id")->dump(), R"({"turnId":"after-timeout"})"));
    r.say(R"({"method":"turn/completed","params":{"sessionId":"root","turnId":"after-timeout","terminal":"completed"}})");
    CHECK(r.count("turn/start") == 3 && r.last("turn/start").get("params")->get_str("displayText") == later);
    std::vector<std::string> shown;
    for (const auto& item : r.snap().transcript) {
        if (item.kind == SessionSnapshot::TranscriptItem::Kind::UserPrompt &&
            (item.text == first || item.text == later)) shown.push_back(item.text);
    }
    CHECK((shown == std::vector<std::string>{first, later}));
}

// A turn Muse began itself ends while the prompt waits for the model: that end is not the open turn's, nor is an error that
// answers something else; the prompt still goes, once.
void another_turns_end_does_not_end_the_waiting_one() {
    Rig r("model-a");
    idle_with_a_new_model(r);
    r.prompt("two");
    const JsonValue ask = r.written.back();
    r.say(R"({"jsonrpc":"2.0","method":"turn/completed","params":{"sessionId":"root","turnId":"own","terminal":"completed"}})");
    r.say(R"({"jsonrpc":"2.0","id":9999,"error":{"code":-32030,"message":"missing_run"}})");
    CHECK(r.snap().open_turn == 2);
    r.say(muse_answers::result(ask.get("id")->dump(), "{}"));
    CHECK(r.snap().open_turn == 2 && r.count("turn/start") == 2);
    CHECK(r.last("turn/start").get("params")->get_str("displayText") == "two");
}

// Another AI's message that waits there reached nobody: a stop, or the host's end, puts it back in the queue.
void a_peers_message_that_waits_for_the_model_is_kept() {
    for (const bool stop : {true, false}) {
        Rig r("model-a");
        idle_with_a_new_model(r);
        CHECK(r.mgr->submit_prompt("s", "MAIL-FROM-BO", nullptr, true, r.now += 10).is_ok());
        CHECK(r.written.back().get_str("method") == "session/setModel");
        if (stop) {
            CHECK(r.mgr->blank_slate("s").is_ok());
        } else {
            r.host.exit_all(1);
            r.polls(3);
            CHECK(r.count("initialize") == 2);  // a fresh host starts for it (recovery.cpp)
        }
        CHECK(r.snap().queue.size() == 1 && r.snap().queue.front().text == "MAIL-FROM-BO" && r.snap().queue.front().is_peer);
    }
}

void a_second_model_write_failure_returns_mail_without_a_go_on() {
    Rig r("model-a", false, true);
    idle_with_a_new_model(r);
    const std::string mail = "mail waiting while the model changes twice";
    const BusGive give{19, 73, true};
    const auto pid = r.mgr->driver_pid("s");
    CHECK(r.mgr->submit_bus_prompt("s", mail, give).is_ok());
    CHECK(r.snap().open_turn == 2 && r.count("turn/start") == 1);
    CHECK(r.snap().unwritten_turn_gives == std::vector<std::uint64_t>{give.attempt});
    const auto& model_b = r.last("session/setModel");
    CHECK(model_b.get("params")->get("model")->get_str("modelId") == "model-b");
    const auto first_reply = muse_answers::result(model_b.get("id")->dump(), "{}");

    CHECK(r.mgr->set_model_or_effort("s", true, "model-c").is_ok());
    r.host.reject_model = "model-c";
    r.host.enqueue_stdout_all(first_reply);
    CHECK(r.mgr->poll_session("s", 0, r.now += 10).is_ok());
    CHECK(r.host.reject_model.empty() && r.count("turn/start") == 1);
    // A returned error may retire the process on the following poll.
    if (r.snap().open_turn != 0) CHECK(r.mgr->poll_session("s", 0, r.now += 10).is_ok());

    const auto record = r.store->get(DriverSessionManager::kSessionKind, "s");
    SessionSnapshot stored;
    CHECK(record && decode_session_record(st::ByteSpan(record->value), stored).is_ok());
    CHECK(stored.open_turn == 0 && stored.queue.size() == 1);
    const auto& pending = stored.queue.front();
    CHECK(pending.text == mail && pending.is_peer && pending.shown && !pending.is_wake);
    CHECK(pending.give == give.attempt && r.mgr->has_queued_bus_attempt(give.attempt));
    CHECK(r.mgr->bus_given(give.bus_session).attempt == give.attempt);
    CHECK(!stored.go_on_owed);

    complete_resumed_turns(r);
    CHECK(r.mgr->driver_pid("s") != pid && r.count("turn/start") == 2);
    const auto sent = r.last("turn/start").get("params")->get_str("displayText").value_or("");
    const std::string suffix = "\n\n" + mail;
    CHECK(sent == mail || (sent.size() >= suffix.size() &&
                           sent.compare(sent.size() - suffix.size(), suffix.size(), suffix) == 0));
}

// The first prompt carries the standing instructions. Refused its model, it never went: the next one has them.
void instructions_a_refused_model_kept_back_go_with_the_next_prompt() {
    Rig r("model-a");
    CHECK(r.mgr->start_driver("s").is_ok());
    r.polls();
    r.choose("model-b");
    r.refuse = "session/setModel";
    CHECK(r.snap().instructions_owed);
    r.prompt("one");
    r.polls(2);
    CHECK(r.snap().open_turn == 0 && r.count("turn/start") == 0 && r.snap().instructions_owed);
}

// A model chosen while a host starts with no prompt waiting, and put back to none before the first one: Muse cannot be told
// that, so the prompt goes to a new host. Chosen before the open is written, or put back before the open is answered too.
void a_choice_put_back_during_a_start_gets_a_new_host() {
    for (const char* until : {"initialize", "session/start", "view/subscribe"}) {
        for (const bool back_at_once : {true, false}) {
            Rig r;
            r.answers = false;
            CHECK(r.mgr->start_driver("s").is_ok());
            const std::size_t hosts = r.host.spawned_specs().size();
            const auto answer = [&] {
                for (const auto& l : muse_answers::at_start(r.written.back().dump(), "root")) r.host.enqueue_stdout_all(l);
                r.polls(1);
            };
            r.choose("model-b");
            while (r.written.back().get_str("method") != until) answer();
            if (back_at_once) r.choose("");
            for (int i = 0; i < 8 && r.mgr->codex_boot_state("s") != "ready"; ++i) answer();
            CHECK(r.mgr->codex_boot_state("s") == "ready");
            if (!back_at_once) r.choose("");
            const bool named = r.last("session/start").get("params")->get_str("modelId") == "model-b";
            CHECK(named == !(back_at_once && std::string(until) == "initialize"));
            r.answers = true;
            r.written.clear();
            r.prompt("hello");
            r.polls();
            CHECK(r.host.spawned_specs().size() == hosts + (named ? 1 : 0));
            CHECK(r.count("turn/start") == 1 && r.count("session/setModel") == 0);
        }
    }
}

// An answer that is not the step's own goes where it belongs: Muse refuses an approval/decide of nexus's while the host
// starts, so the approval is decided again when Muse next tells of it (agent_requests.h MuseApprovals).
void an_approvals_answer_during_the_start_is_read() {
    Rig r;
    r.answers = false;
    r.prompt("hello");
    while (r.written.back().get_str("method") != "view/subscribe") {
        for (const auto& l : muse_answers::at_start(r.written.back().dump(), "root")) r.host.enqueue_stdout_all(l);
        r.polls(1);
    }
    const JsonValue view = r.written.back();
    const char* ask = kApprovalRequest;
    r.say(ask);
    CHECK(r.count("approval/decide") == 1);
    r.say(R"({"jsonrpc":"2.0","id":)" + r.last("approval/decide").get("id")->dump() +
          R"(,"error":{"code":-32000,"message":"stale requirement"}})");
    r.say(ask);
    CHECK(r.count("approval/decide") == 2);
    r.say(muse_answers::result(view.get("id")->dump(), "{}"));
    CHECK(r.written.back().get_str("method") == "subagent/list");
}

// A refusal on the way fails the start with v1's words, the prompt is kept, and a refused roster does not matter.
void a_refused_step_fails_the_start() {
    for (const char* step : {"initialize", "session/start", "view/subscribe"}) {
        Rig r;
        r.refuse = step;
        r.prompt("hello");
        r.polls();
        CHECK(r.count("turn/start") == 0 && r.snap().open_turn == 0 && r.snap().queue.size() == 1);
        CHECK(r.snap().last_error_message == std::string("The harness refused ") + step + ": not this");
    }
    Rig r;
    r.refuse = "subagent/list";
    r.prompt("hello");
    r.polls();
    CHECK(r.count("turn/start") == 1 && !r.snap().last_turn_errored);
}

// v1's 45 s for each call (driver.py Rpc.call), by its name.
void a_step_not_answered_fails_the_start() {
    Rig r;
    r.answers = false;
    r.prompt("hello");
    r.polls(1);
    r.say(muse_answers::result(r.written.back().get("id")->dump(), "{}"));
    r.now += 44'980;
    r.polls(1);
    CHECK(r.snap().driver_alive);
    r.now += 10;
    r.polls(1);
    CHECK(!r.snap().driver_alive);
    CHECK(r.snap().last_error_message.find("no answer to account/read within 45 s") != std::string::npos);
}

}  // namespace

int main() {
#define RUN(call)                       \
    do {                                \
        std::printf("RUN %s\n", #call); \
        std::fflush(stdout);            \
        call;                           \
    } while (0)
    RUN(the_start_and_the_first_turn_are_v1s());
    RUN(nothing_is_asked_ahead());
    RUN(a_resumed_conversation_is_settled());
    RUN(a_model_and_an_effort_chosen_since_reach_muse());
    RUN(a_turn_not_begun_settles_no_summary());
    RUN(a_refused_model_keeps_the_prompt());
    RUN(a_kept_prompt_goes_on_the_new_account());
    RUN(a_stop_before_the_prompt_goes_ends_the_turn());
    RUN(a_stopped_child_cannot_resume_an_unwritten_replacement());
    RUN(refused_restart_checkpoint_drops_the_deferred_person_prompt());
    RUN(a_driver_exit_returns_the_person_prompt_waiting_for_the_model());
    RUN(a_model_timeout_returns_the_persons_prompt_once());
    RUN(restart_keeps_the_prompt_waiting_for_the_model(false));
    RUN(restart_keeps_the_prompt_waiting_for_the_model(true));
    RUN(another_turns_end_does_not_end_the_waiting_one());
    RUN(a_written_unanswered_prompt_warns_only_after_a_power_cut());
    RUN(a_lost_buffered_prompt_keeps_its_warning_at_orderly_stop());
    RUN(a_cut_before_an_immediate_person_write_warns_once());
    RUN(a_tool_confirms_only_the_turn_that_started_it(true));
    RUN(a_tool_confirms_only_the_turn_that_started_it(false));
    RUN(a_refused_answer_checkpoint_keeps_the_buffered_completion());
    RUN(a_refused_own_turn_open_keeps_the_reply_and_completion());
    RUN(a_refused_ended_work_confirmation_keeps_the_reply());
    RUN(a_rejected_first_write_keeps_only_proven_unwritten_person_input());
    RUN(a_retiring_host_gets_no_approval_reply());
    RUN(a_throw_after_the_deferred_prompt_write_retires_the_host());
    RUN(a_deferred_prompt_throw_warns_the_person_without_a_server_restart());
    RUN(a_throw_during_model_selection_keeps_the_timer());
    RUN(a_rejected_first_write_keeps_only_a_proven_unwritten_timer());
    RUN(a_cut_before_an_accepted_timer_write_warns_without_replay());
    RUN(a_lost_buffered_timer_keeps_its_warning_at_orderly_stop());
    RUN(a_peers_message_that_waits_for_the_model_is_kept());
    RUN(a_second_model_write_failure_returns_mail_without_a_go_on());
    RUN(imported_peer_waiting_for_the_model_survives_a_cut());
    RUN(instructions_a_refused_model_kept_back_go_with_the_next_prompt());
    RUN(a_choice_put_back_during_a_start_gets_a_new_host());
    RUN(an_approvals_answer_during_the_start_is_read());
    RUN(a_refused_step_fails_the_start());
    RUN(a_step_not_answered_fails_the_start());
    std::printf("PASS muse_host_test\n");
    return 0;
}

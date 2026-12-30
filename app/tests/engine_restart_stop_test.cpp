// A person's /restart through the window slash path.
// A start that fails on one tab leaves every session of that AI stopped, and the bus stays stopped.
/* A start that works keeps held mail until the person prompts, then each message runs once. */
/* A message for a booting Codex waits in the bus, and is given once when the boot is over. */
#include "app/engine/claude_token.h"
#include "app/engine/engine.h"
#include "app/sync/prompt_outbox.h"
#include "app/sync/transcript_log.h"
#include "app/drivers/protocol.h"
#include "app/drivers/json.h"
#include "app/drivers/session_record.h"
#include "app/drivers/tests/muse_answers.h"
#include "../../core/tests/cases.h"

#include <algorithm>
#include <charconv>
#include <cstddef>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <memory>
#include <optional>
#include <stdexcept>
#include <string>
#include <unistd.h>
#include <utility>
#include <vector>

namespace {

using namespace nexus::app;
namespace dr = nexus::app::drivers;
namespace proto = nexus::app::drivers::proto;

int g_checks = 0;
int g_failed = 0;

#define CHECK(expr)                                                      \
    do {                                                                 \
        ++g_checks;                                                      \
        if (!(expr)) {                                                   \
            ++g_failed;                                                  \
            std::fprintf(stderr, "FAIL line %d: %s\n", __LINE__, #expr); \
        }                                                                \
    } while (0)

bool submit_window_prompt(engine::UnifiedServerEngine& server, std::uint64_t& seq, const std::string& sid,
                          const std::string& text) {
    sync::SyncCommand command;
    command.client_id = "fixture";
    command.client_epoch = 1;
    command.cmd_seq = ++seq;
    command.name = sync::kCmdSessionSubmitPrompt;
    std::string id;
    if (!server.store().transact([&](store::Transaction& tx) {
            return sync::enqueue_prompt_in_tx(tx, command, {sid, text}, id);
        }).is_ok())
        return false;
    (void)server.tick_bus();
    const auto record = server.store().get(sync::kKindSessionStatus, sid);
    sync::SessionStatusRecord status;
    return record && sync::decode_session_status_record(record->value, status) && !status.uncertain_dispatch &&
           status.error_code != "dispatch_failed" && status.error_code != "dispatch_uncertain";
}

class Host final : public dr::ProcessHost {
public:
    explicit Host(bool fail_second_b) : fail_second_b_(fail_second_b) {
        inner_.ends_on_eof = true;
        inner_.set_reply_handler([this](std::string_view line) {
            writes_.emplace_back(line);
            if (!antigravity_ && !muse_) return std::vector<std::string>{};
            dr::JsonValue request;
            if (!dr::parse_json(line, request).is_ok()) return std::vector<std::string>{};
            const auto* id = request.get("id");
            const auto method = request.get_str("method");
            if (!id) return std::vector<std::string>{};
            if (muse_) {
                if (hold_muse_model_ && method == "session/setModel") {
                    muse_model_request_ = id->dump();
                    return std::vector<std::string>{};
                }
                if (method == "turn/start") {
                    return std::vector<std::string>{dr::muse_answers::result(
                        id->dump(), R"({"turnId":"fixture-mail-turn"})")};
                }
                return dr::muse_answers::at_start(line, "cut-mail-muse", "model-a");
            }
            const std::string reply = R"({"jsonrpc":"2.0","id":)" + id->dump() + R"(,"result":)";
            if (method == "session/new" || method == "session/load") {
                const auto answer = reply + R"({"sessionId":"cut-mail-fixture"}})";
                if (hold_antigravity_load_ && method == "session/load") {
                    antigravity_load_answer_ = answer;
                    return std::vector<std::string>{};
                }
                return std::vector<std::string>{answer};
            }
            if (finish_antigravity_ && method == "session/prompt")
                return std::vector<std::string>{reply + R"({"stopReason":"end_turn"}})"};
            return std::vector<std::string>{};
        });
    }
    dr::Status spawn(const dr::HarnessLaunchSpec& spec, const std::vector<int>& preserve_fds,
                     std::unique_ptr<dr::ProcessHandle>& out) override {
        if (fail_second_b_ && spec.cwd.find("wren-b") != std::string::npos) {
            if (++b_spawns_ >= 2) return dr::Status::failed("wren-b refused");
        }
        const auto started = inner_.spawn(spec, preserve_fds, out);
        if (started.is_ok() && muse_start_failure_) {
            out = std::make_unique<WriteFailureHandle>(*this, std::move(out));
        }
        return started;
    }
    const std::vector<std::string>& writes() const { return writes_; }
    void let_starts_work() { fail_second_b_ = false; }
    void speak_antigravity() {
        antigravity_ = true;
    }
    void finish_antigravity_prompts() {
        finish_antigravity_ = true;
    }
    void hold_antigravity_load() { hold_antigravity_load_ = true; }
    bool answer_antigravity_load() {
        if (antigravity_load_answer_.empty()) return false;
        hold_antigravity_load_ = false;
        inner_.enqueue_stdout_all(antigravity_load_answer_);
        antigravity_load_answer_.clear();
        return true;
    }
    void speak_muse() { muse_ = true; }
    void hold_muse_model(bool hold) { hold_muse_model_ = hold; }
    void reject_muse_start_after_model_answer(bool definitely_unwritten) {
        muse_start_failure_ = definitely_unwritten;
    }
    void throw_after_forwarding_muse_start() {
        muse_start_failure_ = false;
        throw_after_muse_start_ = true;
    }
    const std::string& rejected_muse_start() const { return rejected_muse_start_; }
    bool answer_muse_model() {
        if (!muse_model_request_) return false;
        hold_muse_model_ = false;
        inner_.enqueue_stdout_all(dr::muse_answers::result(*muse_model_request_, "{}"));
        muse_model_request_.reset();
        muse_model_acknowledged_ = true;
        return true;
    }
    dr::MockProcessHost& inner() { return inner_; }

private:
    class WriteFailureHandle final : public dr::ProcessHandle {
    public:
        WriteFailureHandle(Host& host, std::unique_ptr<dr::ProcessHandle> inner)
            : host_(host), inner_(std::move(inner)) {}
        dr::Status write_line(std::string_view line) override {
            return write_line_with_evidence(line).status;
        }
        dr::ProcessWriteResult write_line_with_evidence(std::string_view line) override {
            if (host_.muse_model_acknowledged_ && host_.muse_start_failure_) {
                dr::JsonValue request;
                if (dr::parse_json(line, request).is_ok() && request.get_str("method") == "turn/start") {
                    const bool evidence = *host_.muse_start_failure_;
                    host_.muse_start_failure_.reset();
                    host_.rejected_muse_start_ = line;
                    if (host_.throw_after_muse_start_) {
                        (void)inner_->write_line_with_evidence(line);
                        throw std::runtime_error("fixture threw after forwarding deferred turn/start");
                    }
                    return {dr::Status::failed("fixture EPIPE at deferred turn/start"), evidence};
                }
            }
            return inner_->write_line_with_evidence(line);
        }
        dr::Status close_stdin() override { return inner_->close_stdin(); }
        dr::Status read_lines(int timeout, std::vector<std::string>& lines, bool& eof) override {
            return inner_->read_lines(timeout, lines, eof);
        }
        dr::ProcessExit poll_exit() override { return inner_->poll_exit(); }
        dr::Status terminate(bool force) override { return inner_->terminate(force); }
        bool holds_pid() const override { return inner_->holds_pid(); }
        std::int64_t pid() const override { return inner_->pid(); }

    private:
        Host& host_;
        std::unique_ptr<dr::ProcessHandle> inner_;
    };

    dr::MockProcessHost inner_;
    std::vector<std::string> writes_;
    bool fail_second_b_ = false;
    bool antigravity_ = false;
    bool finish_antigravity_ = false;
    bool hold_antigravity_load_ = false;
    std::string antigravity_load_answer_;
    bool muse_ = false;
    bool hold_muse_model_ = false;
    std::optional<std::string> muse_model_request_;
    std::optional<bool> muse_start_failure_;
    std::string rejected_muse_start_;
    bool throw_after_muse_start_ = false;
    bool muse_model_acknowledged_ = false;
    int b_spawns_ = 0;
};

struct Box {
    std::filesystem::path dir;
    bus::ManualClock clock;
    Host host;
    engine::EngineConfig cfg;
    std::unique_ptr<engine::UnifiedServerEngine> eng;
    std::uint64_t seq = 0;
    std::vector<std::string> sessions;

    explicit Box(const char* tag, bool fail_second_b, store::Fs* fs = nullptr) : host(fail_second_b) {
        (void)tag;
        char tmpl[] = "/tmp/nexus-restart-stop-XXXXXX";
        if (char* created = ::mkdtemp(tmpl)) dir = created;
        cfg.state_dir = dir.string();
        cfg.server_guid = "0193a6f2-4c1e-7d3b-9a52-0000000a11e5";
        cfg.game_dir = NEXUS_TEST_REPO_ROOT;
        cfg.repo_root = NEXUS_TEST_REPO_ROOT;
        cfg.allow_window_prompt = [](const std::string&, const std::string&) { return true; };
        cfg.clock_override = &clock;
        cfg.driver_process_host_override = &host;
        cfg.store_fs_override = fs;
        eng = std::make_unique<engine::UnifiedServerEngine>(cfg);
    }
    ~Box() {
        if (eng) eng->close();
        std::error_code ec;
        std::filesystem::remove_all(dir, ec);
    }
    bool restart_server() {
        eng->close();
        eng = std::make_unique<engine::UnifiedServerEngine>(cfg);
        return eng->open(/*is_restart_recovery=*/true, /*live_drivers=*/nullptr).ok();
    }
    bool open_engine() { return eng && !dir.empty() && eng->open().ok(); }
    bool add_ai(const std::string& name) {
        vault::PqIdentity id;
        if (!eng->vault().create_seat_identity(name, name, vault::Owner{"made-up-owner"}, id, true, false).ok()) return false;
        return eng->bus().add_ai(name).ok;
    }
    std::string open_session(const std::string& ai, const std::string& slug, const std::string& project,
                             dr::Harness harness = dr::Harness::Mock, const std::string& account = {}) {
        std::uint64_t sid = 0;
        if (!eng->bus().open_session(ai, sid, slug, "local", true).ok) return {};
        dr::SessionConfig c;
        c.session_id = std::to_string(sid);
        c.ai_name = ai;
        c.harness = harness;
        c.account = account;
        c.binary = "/bin/mock";
        c.project_dir = project;
        std::error_code ec;
        std::filesystem::create_directories(c.project_dir, ec);
        if (harness == dr::Harness::Muse || harness == dr::Harness::Antigravity || harness == dr::Harness::Claude) {
            c.binary = "/bin/sh";  // the wall gets a real program path; Host supplies the vendor protocol
            c.include_project_tools = false;
            c.account_home = (dir / "harness" / dr::harness_name(harness) / ai).string();
            std::filesystem::create_directories(c.account_home, ec);
        }
        if (harness == dr::Harness::Muse) c.model = "model-a";
        if (const auto created = eng->drivers().create_or_update_session(c); !created.is_ok()) {
            std::fprintf(stderr, "could not create fixture session: %s\n", created.message().c_str());
            return {};
        }
        if (const auto started = eng->drivers().start_driver(c.session_id); !started.is_ok()) {
            std::fprintf(stderr, "could not start fixture driver: %s\n", started.message().c_str());
            return {};
        }
        sessions.push_back(c.session_id);
        return c.session_id;
    }
    std::string open_codex(const std::string& ai, const std::string& project) {
        std::uint64_t sid = 0;
        if (!eng->bus().open_session(ai, sid, "main", "local", true).ok) return {};
        dr::SessionConfig c;
        c.session_id = std::to_string(sid);
        c.ai_name = ai;
        c.harness = dr::Harness::Codex;
        c.binary = "/bin/codex";
        c.project_dir = project;
        c.account_home = project;
        c.include_project_tools = false;
        std::error_code ec;
        std::filesystem::create_directories(c.project_dir, ec);
        if (!eng->drivers().create_or_update_session(c).is_ok()) return {};
        if (!eng->drivers().start_driver(c.session_id).is_ok()) return {};
        sessions.push_back(c.session_id);
        return c.session_id;
    }
    void settle() {
        for (int i = 0; i < 8; ++i) {
            for (const auto& sid : sessions) (void)eng->drivers().poll_session(sid, 0, clock.now_ms());
            eng->pump_sync();
            (void)eng->tick_bus();
        }
    }
    void done(std::uint64_t turn) {
        proto::Done d;
        d.turn = turn;
        d.outcome = proto::Outcome::Ok;
        host.inner().enqueue_stdout_all(proto::encode_driver_message(d));
    }
    std::string notice_after(const std::string& sid, std::size_t from) {
        const auto* snap = eng->drivers().session(sid);
        if (!snap) return {};
        std::string answer;
        for (std::size_t i = from; i < snap->transcript.size(); ++i) {
            if (snap->transcript[i].kind == dr::SessionSnapshot::TranscriptItem::Kind::Notice)
                answer = snap->transcript[i].text;
        }
        return answer;
    }
    int count_from(std::size_t from, const std::string& needle) const {
        int n = 0;
        for (std::size_t i = from; i < host.writes().size(); ++i)
            n += host.writes()[i].find(needle) != std::string::npos ? 1 : 0;
        return n;
    }
};

void test_sealed_projection_survives_cold_reopen() {
    store::MemFs mem;
    Box box("sealed-projection", false, &mem);
    if (!box.open_engine() || !box.add_ai("wren")) { CHECK(false); return; }
    const std::string sid = box.open_session("wren", "main", (box.dir / "wren").string());
    if (sid.empty()) { CHECK(false); return; }
    const auto id = std::stoull(sid);
    std::uint64_t turn = 0;
    CHECK(box.eng->drivers().submit_prompt(sid, "start a reply", &turn, false, box.clock.now_ms()).is_ok());
    CHECK(turn != 0);
    const std::string reply = "A finished reply block on a turn still open.";
    box.host.inner().enqueue_stdout_all(proto::encode_driver_message(proto::Text{turn, reply}));
    box.host.inner().enqueue_stdout_all(proto::encode_driver_message(proto::TextEnd{turn}));
    (void)box.eng->tick_bus();

    const auto check_projection = [&](bool original_open) {
        std::uint64_t open_turn = 0;
        std::vector<sync::SyncedTranscriptEntry> entries;
        CHECK(sync::read_session_transcript(box.eng->store(), id, open_turn, entries));
        CHECK((open_turn == turn) == original_open);
        std::size_t replies = 0;
        for (const auto& entry : entries) {
            if (entry.kind != sync::SyncedTranscriptKind::Ai) continue;
            ++replies;
            CHECK(entry.sealed && entry.turn_id == turn && entry.text == reply);
        }
        CHECK(replies == 1);
    };
    check_projection(true);

    // Lose the server before Done. Deny all writes during destruction so it cannot checkpoint the live reply.
    mem.kill();
    box.eng.reset();
    mem.clean_reboot();
    box.eng = std::make_unique<engine::UnifiedServerEngine>(box.cfg);
    if (!box.open_engine()) { CHECK(false); return; }

    // The projection was durable. Publishing the recovered driver state must retain its sealed reply.
    check_projection(true);
    (void)box.eng->tick_bus();
    check_projection(false);
}

// The harness reports a completed compaction while its turn is still open. A refused
// checkpoint must keep the sealed reply and compaction together until both are durable.
void test_compaction_checkpoint_refusal_then_cold_reopen() {
    store::MemFs mem;
    Box box("compaction-refusal", false, &mem);
    if (!box.open_engine() || !box.add_ai("wren")) { CHECK(false); return; }
    const std::string sid = box.open_session("wren", "main", (box.dir / "wren").string());
    if (sid.empty()) { CHECK(false); return; }
    const auto id = std::stoull(sid);
    auto& drivers = box.eng->drivers();
    std::uint64_t turn = 0;
    CHECK(drivers.submit_prompt(sid, "compact this", &turn, false, box.clock.now_ms()).is_ok());
    CHECK(turn != 0);
    (void)box.eng->tick_bus();
    const std::string reply = "The last sentence before compaction.";
    box.host.inner().enqueue_stdout_all(proto::encode_driver_message(proto::Text{turn, reply}));
    CHECK(drivers.poll_session(sid, 0, box.clock.now_ms()).is_ok());
    box.eng->store().set_max_payload_for_test(16);
    box.host.inner().enqueue_stdout_all(proto::encode_driver_message(proto::Compaction{false, true}));
    box.host.inner().enqueue_stdout_all(proto::encode_driver_message(proto::Tool{turn, "Read", "after compaction"}));
    CHECK(!drivers.poll_session(sid, 0, box.clock.now_ms()).is_ok());
    CHECK(!box.eng->store().failed());
    CHECK(drivers.output_checkpoint_pending(sid));
    box.eng->store().set_max_payload_for_test(0x7FFFFFFFu);
    // No more driver output. A normal poll must retry the failed boundary by itself.
    CHECK(drivers.poll_session(sid, 0, box.clock.now_ms()).is_ok());
    CHECK(!drivers.output_checkpoint_pending(sid));
    const auto check_projection = [&] {
        std::uint64_t open_turn = 0;
        std::vector<sync::SyncedTranscriptEntry> entries;
        CHECK(sync::read_session_transcript(box.eng->store(), id, open_turn, entries));
        std::size_t replies = 0, notices = 0, tools = 0;
        for (const auto& entry : entries) {
            if (entry.turn_id != turn) continue;
            if (entry.kind == sync::SyncedTranscriptKind::Ai && entry.text == reply) {
                CHECK(entry.sealed && notices == 0);
                ++replies;
            }
            if (entry.text == "Context compacted.") {
                CHECK(replies == 1);
                ++notices;
            }
            if (entry.kind == sync::SyncedTranscriptKind::Tool) {
                CHECK(notices == 1 && entry.text.find("after compaction") != std::string::npos);
                ++tools;
            }
        }
        CHECK(replies == 1 && notices == 1 && tools == 1);
    };
    (void)box.eng->tick_bus();
    check_projection();
    mem.kill();
    box.eng.reset();
    mem.clean_reboot();
    box.eng = std::make_unique<engine::UnifiedServerEngine>(box.cfg);
    if (!box.open_engine()) { CHECK(false); return; }
    (void)box.eng->tick_bus();
    check_projection();
}

// A later delta may finish text before a durable notice while the new tail is
// still streaming. Crash before TextEnd. Only the earlier sealed block is required.
void test_resolved_notice_cut_survives_cold_reopen() {
    store::MemFs mem;
    Box box("notice-cut", false, &mem);
    if (!box.open_engine() || !box.add_ai("wren")) { CHECK(false); return; }
    const std::string sid = box.open_session("wren", "main", (box.dir / "wren").string());
    if (sid.empty()) { CHECK(false); return; }
    const auto id = std::stoull(sid);
    std::uint64_t turn = 0;
    CHECK(box.eng->drivers().submit_prompt(sid, "start", &turn, false, box.clock.now_ms()).is_ok());
    CHECK(turn != 0);
    box.host.inner().enqueue_stdout_all(proto::encode_driver_message(proto::Text{turn, "Hello world"}));
    CHECK(box.eng->drivers().poll_session(sid, 0, box.clock.now_ms()).is_ok());
    CHECK(box.eng->drivers().append_mid_turn_notice(sid, "marker").is_ok());
    const auto check_projection = [&](const std::string& expected) {
        std::uint64_t open_turn = 0;
        std::vector<sync::SyncedTranscriptEntry> entries;
        CHECK(sync::read_session_transcript(box.eng->store(), id, open_turn, entries));
        std::size_t before = 0, markers = 0;
        for (const auto& entry : entries) {
            if (entry.turn_id != turn) continue;
            if (entry.kind == sync::SyncedTranscriptKind::Ai && markers == 0) {
                CHECK(entry.sealed && entry.text == expected);
                ++before;
            }
            if (entry.text == "marker") ++markers;
        }
        CHECK(before == 1 && markers == 1);
    };
    (void)box.eng->tick_bus();
    check_projection("Hello ");
    box.host.inner().enqueue_stdout_all(proto::encode_driver_message(proto::Text{turn, " after "}));
    (void)box.eng->tick_bus();
    check_projection("Hello world");
    mem.kill();
    box.eng.reset();
    mem.clean_reboot();
    box.eng = std::make_unique<engine::UnifiedServerEngine>(box.cfg);
    if (!box.open_engine()) { CHECK(false); return; }
    (void)box.eng->tick_bus();
    check_projection("Hello world");
}

std::string mid_of(const std::string& sent);

void test_partial_start_keeps_the_bus_stopped() {
    Box box("partial", true);
    if (!box.open_engine()) { CHECK(false); return; }
    CHECK(box.add_ai("wren"));
    CHECK(box.add_ai("ivy"));
    const std::string a = box.open_session("wren", "main", (box.dir / "wren-a").string());
    const std::string b = box.open_session("wren", "side", (box.dir / "wren-b").string());
    CHECK(box.open_session("ivy", "main", (box.dir / "ivy").string()).empty() == false);
    CHECK(!a.empty() && !b.empty());
    CHECK(box.eng->drivers().submit_prompt(a, "open", nullptr, false, box.clock.now_ms()).is_ok());
    CHECK(box.eng->drivers().submit_prompt(a, "HELD-QUEUE-MAIL", nullptr, true, box.clock.now_ms()).is_ok());
    CHECK(box.eng->drivers().session(a)->queue.size() == 1);
    const auto from_tx = box.eng->drivers().session(a)->transcript.size();
    const auto from_wr = box.host.writes().size();
    CHECK(submit_window_prompt(*box.eng, box.seq, a, "/restart"));
    box.settle();
    const std::string answer = box.notice_after(a, from_tx);
    CHECK(answer.find("the start failed") != std::string::npos);
    CHECK(answer.find("It is ready") == std::string::npos);
    CHECK(box.eng->drivers().session(a)->stopped_by_person);
    CHECK(box.eng->drivers().session(b)->stopped_by_person);
    CHECK(box.eng->bus().stopped("wren"));
    CHECK(box.eng->drivers().session(a)->queue.size() == 1);
    CHECK(box.count_from(0, "HELD-QUEUE-MAIL") == 0);
    const std::string sent = box.eng->handle_rpc(
        "ivy", R"({"op":"bus.send","to":"wren","subject":"hello","body":"HELD-AFTER-FAIL"})");
    CHECK(sent.find("message_id") != std::string::npos);
    box.settle();
    const auto key = sent.find("message_id");
    const auto q1 = sent.find('"', key + 12);
    const auto q2 = q1 == std::string::npos ? q1 : sent.find('"', q1 + 1);
    const std::string mid = (q1 != std::string::npos && q2 != std::string::npos) ? sent.substr(q1 + 1, q2 - q1 - 1) : std::string();
    const auto status = box.eng->handle_rpc(
        "ivy", std::string(R"({"op":"bus.status","message_id":")") + mid + R"("})" );
    CHECK(box.eng->bus().stopped("wren"));
    CHECK(box.count_from(from_wr, "HELD-QUEUE-MAIL") == 0);
    CHECK(box.count_from(from_wr, "HELD-AFTER-FAIL") == 0);
    CHECK(status.find("STOPPED") != std::string::npos);
    std::fprintf(stderr, "partial answer: %s\nstatus: %s\n", answer.c_str(), status.c_str());
}

void test_restart_delivers_held_mail_once() {
    Box box("once", false);
    if (!box.open_engine()) { CHECK(false); return; }
    CHECK(box.add_ai("wren"));
    CHECK(box.add_ai("ivy"));
    const std::string a = box.open_session("wren", "main", (box.dir / "wren").string());
    CHECK(!box.open_session("ivy", "main", (box.dir / "ivy").string()).empty());
    CHECK(box.eng->drivers().submit_prompt(a, "open", nullptr, false, box.clock.now_ms()).is_ok());
    box.settle();
    CHECK(box.eng->drivers().submit_prompt(a, "HELD-QUEUE-MAIL", nullptr, true, box.clock.now_ms()).is_ok());
    CHECK(box.eng->drivers().session(a)->queue.size() == 1);
    CHECK(submit_window_prompt(*box.eng, box.seq, a, "/stop"));
    box.settle();
    CHECK(box.eng->bus().stopped("wren"));
    CHECK(box.eng->drivers().session(a)->stopped_by_person);
    CHECK(box.eng->drivers().session(a)->queue.size() == 1);
    const std::string sent = box.eng->handle_rpc(
        "ivy", R"({"op":"bus.send","to":"wren","subject":"hello","body":"HELD-BUS-MAIL"})");
    CHECK(sent.find("message_id") != std::string::npos);
    box.settle();
    CHECK(box.eng->drivers().session(a)->queue.size() == 1);
    const auto from = box.host.writes().size();
    CHECK(submit_window_prompt(*box.eng, box.seq, a, "/restart"));
    box.settle();
    CHECK(box.eng->bus().stopped("wren"));
    proto::Hello hello;
    hello.harness = "mock";
    box.host.inner().enqueue_stdout_all(proto::encode_driver_message(hello));
    box.settle();
    const int queued = box.count_from(from, "HELD-QUEUE-MAIL");
    const int bus_mail = box.count_from(from, "HELD-BUS-MAIL");
    CHECK(queued == 0);
    CHECK(bus_mail == 0);
    CHECK(box.eng->drivers().session(a)->queue.size() == 1);
    CHECK(box.eng->drivers().session(a)->await_person);
    CHECK(!box.eng->drivers().session(a)->stopped_by_person);
    CHECK(!box.eng->bus().stopped("wren"));
    CHECK(box.eng->bus().awaiting_person("wren"));
    const std::string status = box.eng->handle_rpc(
        "ivy", std::string(R"({"op":"bus.status","message_id":")") + mid_of(sent) + R"("})" );
    CHECK(status.find("STOPPED") != std::string::npos);
    CHECK(submit_window_prompt(*box.eng, box.seq, a, "person goes first"));
    box.settle();
    const auto* during = box.eng->drivers().session(a);
    CHECK(during && during->open_turn != 0);
    CHECK(box.count_from(from, "HELD-QUEUE-MAIL") == 0);
    CHECK(box.count_from(from, "HELD-BUS-MAIL") <= 1);
    bool seen_person = false;
    bool person_before_mail = true;
    for (std::size_t i = from; i < box.host.writes().size(); ++i) {
        const auto& w = box.host.writes()[i];
        if (w.find("person goes first") != std::string::npos) seen_person = true;
        if ((w.find("HELD-BUS-MAIL") != std::string::npos || w.find("HELD-QUEUE-MAIL") != std::string::npos) &&
            !seen_person)
            person_before_mail = false;
    }
    CHECK(seen_person);
    CHECK(person_before_mail);
    box.done(during->open_turn);
    box.settle();
    if (const auto* again = box.eng->drivers().session(a); again && again->open_turn != 0) {
        box.done(again->open_turn);
        box.settle();
    }
    CHECK(box.count_from(from, "HELD-QUEUE-MAIL") == 1);
    CHECK(box.count_from(from, "HELD-BUS-MAIL") == 1);
}

constexpr const char* kAgain = "this message is given to you again. A restart of nexus cut the turn";

bool marked_replay(const std::string& write, const std::string& body) {
    const auto at = write.find(body);
    if (at == std::string::npos) return false;
    const auto after = at + body.size();
    const auto notice = write.find(kAgain, after);
    return notice != std::string::npos && notice < write.find("MAIL-", after);
}

bool saw_marked_replay(const Box& box, std::size_t from, const std::string& body) {
    const auto& writes = box.host.writes();
    return std::any_of(writes.begin() + static_cast<std::ptrdiff_t>(from), writes.end(),
                       [&](const std::string& write) { return marked_replay(write, body); });
}

// v1 Hub::cutTurnMail (hub.cpp:2175-2216): mail in the turn a restart cut is given once more, saying so, with nobody
// prompting; its sender reads that it waits again, not DELIVERED. Mail of a turn that ended is never given again.
void test_a_cut_turns_mail_is_given_again() {
    Box box("cutmail", false);
    if (!box.open_engine()) { CHECK(false); return; }
    CHECK(box.add_ai("wren"));
    CHECK(box.add_ai("ivy"));
    const std::string a = box.open_session("wren", "main", (box.dir / "wren").string());
    CHECK(!a.empty());
    if (a.empty()) return;
    CHECK(!box.open_session("ivy", "main", (box.dir / "ivy").string()).empty());
    const auto send = [&](const char* body) {
        const std::string sent = box.eng->handle_rpc(
            "ivy", std::string(R"({"op":"bus.send","to":"wren","subject":"hello","body":")") + body + R"("})");
        box.settle();
        return mid_of(sent);
    };
    const auto status = [&](const std::string& id) {
        return box.eng->handle_rpc("ivy", R"({"op":"bus.status","message_id":")" + id + R"("})");
    };
    const std::string ended = send("MAIL-OF-AN-ENDED-TURN");
    CHECK(box.count_from(0, "MAIL-OF-AN-ENDED-TURN") == 1);
    const auto first_turn = box.eng->drivers().session(a)->open_turn;
    CHECK(first_turn != 0);
    if (first_turn == 0) return;
    box.done(first_turn);
    box.settle();
    CHECK(box.eng->drivers().session(a)->open_turn == 0);
    const std::string opened = send("MAIL-THAT-OPENED");
    const std::string steered = send("MAIL-STEERED-IN");
    const std::string last = send("MAIL-STEERED-LAST");
    CHECK(box.eng->drivers().session(a)->open_turn != 0);
    // What the person sees of each, once however often it is given.
    const auto shown_once = [&] {
        for (const std::string body : {"MAIL-OF-AN-ENDED-TURN", "MAIL-THAT-OPENED", "MAIL-STEERED-IN", "MAIL-STEERED-LAST"}) {
            const auto& rows = box.eng->drivers().session(a)->transcript;
            if (std::count_if(rows.begin(), rows.end(), [&](const auto& row) {
                    return row.text.find(body) != std::string::npos;
                }) != 1) return false;
        }
        return true;
    };
    CHECK(shown_once());
    CHECK(box.count_from(0, "MAIL-THAT-OPENED") == 1 && box.count_from(0, "MAIL-STEERED-IN") == 1);
    CHECK(status(opened).find("DELIVERED") != std::string::npos);

    if (!box.restart_server()) { CHECK(false); return; }
    for (const auto& id : {opened, steered, last}) {
        CHECK(status(id).find("QUEUED") != std::string::npos && status(id).find("nexus gives it again") != std::string::npos);
    }
    CHECK(status(ended).find("DELIVERED") != std::string::npos);
    const auto from = box.host.writes().size();
    box.settle();
    CHECK(box.count_from(from, "The session was interrupted. Please continue") == 0);
    CHECK(box.count_from(from, "MAIL-THAT-OPENED") == 1 && box.count_from(from, "MAIL-STEERED-IN") == 1);
    CHECK(saw_marked_replay(box, from, "MAIL-THAT-OPENED"));
    CHECK(saw_marked_replay(box, from, "MAIL-STEERED-IN"));
    CHECK(box.count_from(from, "MAIL-STEERED-LAST") == 1 && saw_marked_replay(box, from, "MAIL-STEERED-LAST"));
    CHECK(shown_once());
    CHECK(box.count_from(from, "MAIL-OF-AN-ENDED-TURN") == 0);
    CHECK(status(opened).find("DELIVERED") != std::string::npos);

    // Cut again before it ended: given again; ended, then a restart: not.
    if (!box.restart_server()) { CHECK(false); return; }
    const auto second = box.host.writes().size();
    box.settle();
    CHECK(box.count_from(second, "MAIL-THAT-OPENED") == 1);
    CHECK(box.count_from(second, "MAIL-STEERED-IN") == 1);
    CHECK(saw_marked_replay(box, second, "MAIL-THAT-OPENED"));
    CHECK(saw_marked_replay(box, second, "MAIL-STEERED-IN"));
    CHECK(shown_once());
    for (int i = 0; i < 4 && box.eng->drivers().session(a)->open_turn != 0; ++i) {
        box.done(box.eng->drivers().session(a)->open_turn);
        box.settle();
    }
    if (!box.restart_server()) { CHECK(false); return; }
    const auto third = box.host.writes().size();
    box.settle();
    CHECK(box.count_from(third, "MAIL-") == 0);

    // The open turn can outlive the bus record that supplied it. Its driver still needs to continue.
    const auto orphan = send("MAIL-MISSING-ITS-RECEIPT");
    CHECK(!orphan.empty() && status(orphan).find("DELIVERED") != std::string::npos);
    CHECK(box.eng->drivers().session(a)->open_turn != 0);
    CHECK(box.eng->store().transact([&](store::Transaction& tx) {
        return tx.erase("bus.msg", orphan);
    }).is_ok());
    if (!box.restart_server()) { CHECK(false); return; }
    const auto fourth = box.host.writes().size();
    box.settle();
    CHECK(box.count_from(fourth, "The session was interrupted. Please continue") == 1);
    CHECK(box.count_from(fourth, "MAIL-MISSING-ITS-RECEIPT") == 0);
}

// v1 Hub::putBack gives mail from an interrupted turn before prompts queued behind it.
void test_cut_mail_precedes_the_person_prompt_queued_behind_it() {
    constexpr auto mail = "MAIL-BEFORE-QUEUED-PERSON";
    constexpr auto person = "PERSON-QUEUED-BEHIND-CUT-MAIL";
    Box box("cut-before-queue", false);
    if (!box.open_engine() || !box.add_ai("wren") || !box.add_ai("ivy")) { CHECK(false); return; }
    const auto sid = box.open_session("wren", "main", (box.dir / "wren").string());
    if (sid.empty() || box.open_session("ivy", "main", (box.dir / "ivy").string()).empty()) { CHECK(false); return; }
    const auto id = mid_of(box.eng->handle_rpc(
        "ivy", std::string(R"({"op":"bus.send","to":"wren","subject":"hello","body":")") + mail + R"("})"));
    CHECK(!id.empty());
    box.settle();
    CHECK(box.eng->bus().delivery_status("ivy", id).find("DELIVERED") != std::string::npos);
    const auto* before = box.eng->drivers().session(sid);
    CHECK(before && before->open_turn != 0 && before->open_turn_is_peer);
    if (!before || before->open_turn == 0) return;
    const auto cut_turn = before->open_turn;
    CHECK(submit_window_prompt(*box.eng, box.seq, sid, person));
    box.settle();
    before = box.eng->drivers().session(sid);
    CHECK(before && before->open_turn == cut_turn && before->queue.size() == 1 && before->queue.front().text == person);
    CHECK(box.count_from(0, mail) == 1 && box.count_from(0, person) == 0);

    box.eng->stop();
    CHECK(box.count_from(0, person) == 0);
    const auto from = box.host.writes().size();
    if (!box.restart_server()) { CHECK(false); return; }
    const auto waiting = box.eng->bus().delivery_status("ivy", id);
    CHECK(waiting.find("QUEUED") != std::string::npos && waiting.find("nexus gives it again") != std::string::npos);
    box.settle();
    // A recovery wake may run before the mail. Finish up to two turns to let
    // both the replay and the later person prompt reach the driver.
    for (int i = 0; i < 2 && (box.count_from(from, mail) == 0 || box.count_from(from, person) == 0); ++i) {
        const auto* snap = box.eng->drivers().session(sid);
        if (!snap || snap->open_turn == 0) break;
        box.done(snap->open_turn);
        box.settle();
    }
    CHECK(box.count_from(from, mail) == 1 && box.count_from(from, person) == 1);
    const auto& writes = box.host.writes();
    const auto first = writes.begin() + static_cast<std::ptrdiff_t>(from);
    const auto replay = std::find_if(first, writes.end(), [&](const std::string& line) {
        return line.find(mail) != std::string::npos;
    });
    const auto prompted = std::find_if(first, writes.end(), [&](const std::string& line) {
        return line.find(person) != std::string::npos;
    });
    CHECK(replay != writes.end() && prompted != writes.end());
    if (replay != writes.end() && prompted != writes.end()) {
        CHECK(replay < prompted || (replay == prompted && replay->find(mail) < replay->find(person)));
        CHECK(replay->find(id) != std::string::npos && marked_replay(*replay, mail));
    }
    CHECK(box.eng->bus().delivery_status("ivy", id).find("DELIVERED") != std::string::npos);
}

// Startup puts cut mail back into the driver's queue before later work, even
// while the account must wait. /clear then has the same boundary as before a cut.
void test_cut_mail_waits_in_the_queue_during_a_credit_hold(bool clear) {
    constexpr auto account = "fixture-account";
    constexpr auto mail = "MAIL-CUT-BEFORE-CREDIT-HOLD";
    constexpr auto person = "PERSON-WAITING-BEHIND-CUT";
    constexpr auto fresh = "MAIL-STILL-ON-THE-BUS";
    store::MemFs mem;
    Box box("cut-credits", false, &mem);
    if (!box.open_engine() || !box.add_ai("wren") || !box.add_ai("ivy")) { CHECK(false); return; }
    const auto sid = box.open_session("wren", "main", (box.dir / "wren").string(), dr::Harness::Mock, account);
    if (sid.empty() || box.open_session("ivy", "main", (box.dir / "ivy").string()).empty()) { CHECK(false); return; }
    const auto send = [&](const char* body) {
        return mid_of(box.eng->handle_rpc(
            "ivy", std::string(R"({"op":"bus.send","to":"wren","subject":"work","body":")") + body + R"("})"));
    };
    const auto cut = [&] {
        mem.kill();
        box.eng.reset();
        mem.clean_reboot();
        box.eng = std::make_unique<engine::UnifiedServerEngine>(box.cfg);
        return box.eng->open(true, nullptr).ok();
    };
    const auto id = send(mail);
    box.settle();
    CHECK(!id.empty() && box.count_from(0, mail) == 1);
    CHECK(submit_window_prompt(*box.eng, box.seq, sid, person));
    const auto* before = box.eng->drivers().session(sid);
    if (!before || !before->opening_give || before->queue.size() != 1) { CHECK(false); return; }
    const auto original = before->opening_give;
    const auto binding = before->global_id;
    const auto reset = box.clock.now_ms() / 1000 + 300;
    CHECK(dr::CreditsBook::record_out(box.eng->store(), account, reset).is_ok());
    const auto from = box.host.writes().size();
    const auto spawns = box.host.inner().spawned_specs().size();
    if (!cut()) { CHECK(false); return; }
    (void)box.eng->tick_bus();
    const auto* held = box.eng->drivers().session(sid);
    if (!held || held->queue.size() != 2) { CHECK(false); return; }
    const auto attempt = held->queue.front().give;
    const auto rank = held->queue.front().replay_order;
    CHECK(attempt && attempt != original && rank != 0);
    CHECK(held->queue.front().text.find(id) != std::string::npos && marked_replay(held->queue.front().text, mail));
    CHECK(held->queue.back().text == person && !held->queue.back().is_peer);
    const auto state = box.eng->bus().snapshot();
    CHECK(std::any_of(state.messages.begin(), state.messages.end(), [&](const auto& m) {
        return m.id == id && m.stage == bus::MessageStage::Delivered && m.attempt == attempt && m.given_again;
    }));
    CHECK(held->driver_down && held->credits.held_out(box.clock.now_ms()) && held->credits.reset_at() == reset);
    CHECK(!held->driver_alive && held->open_turn == 0);
    std::string fresh_id;
    if (clear) {
        // Fresh mail still belongs to the bus. Clearing a conversation must not discard it.
        fresh_id = send(fresh);
        CHECK(!fresh_id.empty());
        box.settle();
        CHECK(submit_window_prompt(*box.eng, box.seq, sid, "/clear"));
    }
    if (!cut()) { CHECK(false); return; }
    (void)box.eng->tick_bus();
    box.clock.set(reset * 1000 - 1);
    box.settle();
    held = box.eng->drivers().session(sid);
    if (!held) { CHECK(false); return; }
    CHECK(held->global_id == binding && held->config.account == account && held->credits.held_out(box.clock.now_ms()));
    CHECK(dr::CreditsBook::until(box.eng->store(), account, box.clock.now_ms() / 1000) == reset);
    CHECK(!held->driver_alive && !held->open_turn && box.host.inner().spawned_specs().size() == spawns);
    CHECK(box.count_from(from, mail) == 0 && box.count_from(from, person) == 0 && box.count_from(from, fresh) == 0);
    CHECK(box.eng->drivers().has_queued_bus_attempt(attempt) == !clear);
    if (clear) {
        CHECK(held->queue.empty());
        const auto waiting = box.eng->bus().snapshot();
        CHECK(std::any_of(waiting.messages.begin(), waiting.messages.end(), [&](const auto& m) {
            return m.id == fresh_id && m.stage == bus::MessageStage::Held && !m.attempt && !m.replay_order;
        }));
    } else {
        CHECK(held->queue.size() == 2 && held->queue.front().give == attempt &&
              held->queue.front().replay_order == rank && held->queue.back().text == person);
    }

    box.clock.advance(1);
    box.settle();
    if (clear) {
        CHECK(box.eng->bus().delivery_status("ivy", fresh_id).find("DELIVERED") != std::string::npos);
        CHECK(box.count_from(from, fresh) == 1 && !saw_marked_replay(box, from, fresh));
        CHECK(box.count_from(from, mail) == 0 && box.count_from(from, person) == 0);
    } else {
        CHECK(box.count_from(from, mail) == 1 && saw_marked_replay(box, from, mail));
        CHECK(box.count_from(from, person) == 0);
        const auto* running = box.eng->drivers().session(sid);
        if (!running || !running->open_turn) { CHECK(false); return; }
        CHECK(running->turn_gives == std::vector<std::uint64_t>{attempt});
        box.done(running->open_turn);
        box.settle();
        CHECK(box.count_from(from, mail) == 1 && box.count_from(from, person) == 1);
    }
}

// An orderly stop checkpoints an unwritten steer in the driver queue. Written mail goes back to the bus,
// with its warning, and still precedes the later unwritten steer when the server reopens.
void test_cut_mail_distinguishes_a_held_steer() {
    constexpr auto written_body = "MAIL-WRITTEN-STEER";
    constexpr auto held_body = "MAIL-HELD-STEER";
    Box box("cut-held-steer", false);
    box.host.speak_antigravity();
    if (!box.open_engine()) { CHECK(false); return; }
    CHECK(box.add_ai("wren"));
    CHECK(box.add_ai("ivy"));
    const auto sid = box.open_session("wren", "main", (box.dir / "wren").string(), dr::Harness::Antigravity);
    CHECK(!sid.empty());
    if (sid.empty()) return;
    CHECK(!box.open_session("ivy", "main", (box.dir / "ivy").string()).empty());
    CHECK(box.eng->bus().set_duty("wren", bus::Duty::On).ok);
    box.settle();

    CHECK(submit_window_prompt(*box.eng, box.seq, sid, "start a turn"));
    box.settle();
    box.host.inner().enqueue_stdout_all(
        R"({"method":"session/update","params":{"sessionId":"cut-mail-fixture","update":{"sessionUpdate":"agent_message_chunk","content":{"type":"text","text":"working"}}}})");
    box.settle();
    box.clock.advance(1'000);
    box.settle();

    const auto send = [&](const char* body) {
        auto id = mid_of(box.eng->handle_rpc(
            "ivy", std::string(R"({"op":"bus.send","to":"wren","subject":"hello","body":")") + body + R"("})"));
        CHECK(!id.empty());
        box.settle();
        return id;
    };
    const auto status = [&](const std::string& id) {
        return box.eng->bus().delivery_status("ivy", id);
    };
    const auto written = send(written_body);
    CHECK(status(written).find("DELIVERED") != std::string::npos);
    CHECK(box.count_from(0, written_body) == 1);

    CHECK(box.eng->drivers().begin_mcp_wait(sid, "fixture-wait").is_ok());
    const auto held = send(held_body);
    CHECK(status(held).find("DELIVERED") != std::string::npos);
    CHECK(box.count_from(0, held_body) == 0);
    const auto* before = box.eng->drivers().session(sid);
    CHECK(before && before->open_turn != 0 && before->pending_steers.size() == 1);

    box.eng->stop();
    CHECK(box.count_from(0, held_body) == 0);
    const auto replay = box.host.writes().size();
    box.host.finish_antigravity_prompts();
    box.eng = std::make_unique<engine::UnifiedServerEngine>(box.cfg);
    if (!box.eng->open(/*is_restart_recovery=*/true, /*live_drivers=*/nullptr).ok()) { CHECK(false); return; }
    const auto written_wait = status(written);
    const auto held_wait = status(held);
    CHECK(written_wait.find("QUEUED") != std::string::npos &&
          written_wait.find("nexus gives it again") != std::string::npos);
    CHECK(held_wait.find("DELIVERED") != std::string::npos &&
          held_wait.find("nexus gives it again") == std::string::npos);
    const auto* recovered = box.eng->drivers().session(sid);
    CHECK(recovered);
    if (recovered) {
        CHECK(std::count_if(recovered->queue.begin(), recovered->queue.end(), [&](const auto& prompt) {
            return prompt.give != 0 && prompt.text.find(held_body) != std::string::npos;
        }) == 1);
    }
    for (int i = 0; i < 12; ++i) {
        box.clock.advance(1'000);
        box.settle();
    }
    CHECK(box.count_from(replay, written_body) == 1);
    CHECK(box.count_from(replay, held_body) == 1);
    CHECK(saw_marked_replay(box, replay, written_body));
    CHECK(!saw_marked_replay(box, replay, held_body));
    const auto& writes = box.host.writes();
    const auto replay_start = writes.begin() + static_cast<std::ptrdiff_t>(replay);
    const auto written_again = std::find_if(replay_start, writes.end(), [&](const std::string& line) {
        return line.find(written_body) != std::string::npos;
    });
    const auto held_first_write = std::find_if(replay_start, writes.end(), [&](const std::string& line) {
        return line.find(held_body) != std::string::npos;
    });
    CHECK(written_again != writes.end() && held_first_write != writes.end() &&
          (written_again < held_first_write ||
           (written_again == held_first_write && written_again->find(written_body) < held_first_write->find(held_body))));
    CHECK(status(written).find("DELIVERED") != std::string::npos);
    CHECK(status(held).find("DELIVERED") != std::string::npos);
}

// The bus has handed the mail to the session when Muse's model request expires. The replacement host
// takes it from that session's queue on the original receipt, with no warning that it was read before.
void test_muse_model_failure_keeps_accepted_mail() {
    constexpr auto body = "MAIL-WAITING-FOR-MUSE-MODEL";
    for (const bool timeout : {true, false}) {
        Box box(timeout ? "muse-model-timeout" : "muse-model-refusal", false);
        box.host.speak_muse();
        if (!box.open_engine()) { CHECK(false); return; }
        CHECK(box.add_ai("wren"));
        CHECK(box.add_ai("ivy"));
        const auto sid = box.open_session("wren", "main", (box.dir / "wren").string(), dr::Harness::Muse);
        CHECK(!sid.empty());
        if (sid.empty()) return;
        CHECK(!box.open_session("ivy", "main", (box.dir / "ivy").string()).empty());
        CHECK(box.eng->bus().set_duty("wren", bus::Duty::On).ok);
        box.settle();
        CHECK(!box.eng->drivers().driver_not_ready(sid));
        CHECK(box.eng->drivers().set_model_or_effort(sid, true, "model-b").is_ok());

        box.host.hold_muse_model(true);
        const auto before_send = box.host.writes().size();
        const auto id = mid_of(box.eng->handle_rpc(
            "ivy", std::string(R"({"op":"bus.send","to":"wren","subject":"model","body":")") + body + R"("})"));
        CHECK(!id.empty());
        box.settle();

        const auto receipt = [&] {
            const auto state = box.eng->bus().snapshot();
            const auto it = std::find_if(state.messages.begin(), state.messages.end(),
                                         [&](const auto& message) { return message.id == id; });
            CHECK(it != state.messages.end());
            return it == state.messages.end() ? bus::BusMessage{} : *it;
        };
        const auto accepted = receipt();
        CHECK(accepted.stage == bus::MessageStage::Delivered && accepted.attempt != 0 && !accepted.given_again);
        CHECK(box.eng->bus().delivery_status("ivy", id).find("DELIVERED") != std::string::npos);
        const auto waiting_turn = box.eng->drivers().session(sid)->open_turn;
        CHECK(waiting_turn != 0 && box.eng->drivers().session(sid)->open_turn_is_peer);
        CHECK(box.eng->drivers().session(sid)->unwritten_turn_gives ==
              std::vector<std::uint64_t>{accepted.attempt});
        CHECK(box.count_from(before_send, "\"method\":\"session/setModel\"") == 1);
        CHECK(box.count_from(before_send, body) == 0);

        if (timeout) {
            box.clock.advance(44'999);
            box.settle();
            CHECK(box.eng->drivers().session(sid)->open_turn == waiting_turn);
            CHECK(box.count_from(before_send, body) == 0);
            box.clock.advance(1);
        } else {
            if (box.host.writes().size() == before_send) { CHECK(false); return; }
            dr::JsonValue request;
            CHECK(dr::parse_json(box.host.writes().back(), request).is_ok());
            CHECK(request.get_str("method") == "session/setModel" && request.get("id"));
            if (!request.get("id")) return;
            box.host.inner().enqueue_stdout_all(
                R"({"jsonrpc":"2.0","id":)" + request.get("id")->dump() +
                R"(,"error":{"code":-32602,"message":"fixture refused model"}})");
        }
        box.settle();
        const auto* failed = box.eng->drivers().session(sid);
        CHECK(failed->last_error_message.find(timeout ? "no answer to session/setModel within 45 s"
                                                      : "fixture refused model") != std::string::npos);
        CHECK(failed->open_turn == 0 && failed->unwritten_turn_gives.empty() && failed->turn_gives.empty());
        CHECK(failed->queue.size() == 1);
        if (!failed->queue.empty()) {
            const auto& queued = failed->queue.front();
            CHECK(queued.is_peer && !queued.is_wake && queued.give == accepted.attempt);
            CHECK(queued.text.find(body) != std::string::npos && queued.text.find(kAgain) == std::string::npos);
        }
        CHECK(receipt() == accepted);

        box.host.hold_muse_model(false);
        if (!timeout) {
            box.clock.advance(45'000);
            box.settle();
            CHECK(box.count_from(before_send, body) == 0);
            CHECK(box.count_from(before_send, "\"method\":\"session/setModel\"") == 1);
            CHECK(box.eng->drivers().set_model_or_effort(sid, true, "model-a").is_ok());
        }
        for (int i = 0; i < 12; ++i) {
            box.clock.advance(1'000);
            box.settle();
        }
        const auto* retried = box.eng->drivers().session(sid);
        CHECK(retried->open_turn != 0 && retried->open_turn != waiting_turn && retried->open_turn_is_peer);
        CHECK(retried->queue.empty() && retried->turn_gives == std::vector<std::uint64_t>{accepted.attempt});
        CHECK(box.count_from(before_send, body) == 1);
        CHECK(box.count_from(before_send, "\"method\":\"turn/start\"") == 1);
        CHECK(!saw_marked_replay(box, before_send, body));
        if (timeout) CHECK(box.count_from(before_send, "\"method\":\"initialize\"") == 1);
        CHECK(receipt() == accepted);

        box.host.inner().enqueue_stdout_all(
            R"({"method":"turn/completed","params":{"sessionId":"cut-mail-muse","turnId":"fixture-mail-turn","terminal":"completed"}})");
        box.settle();
        CHECK(box.eng->drivers().session(sid)->open_turn == 0);
        CHECK(box.count_from(before_send, body) == 1 && receipt() == accepted);
    }
}

// Only the original delivery is ambiguous. The engine gives the recipient a
// content-free notice, which can wait behind Muse's model selection.
void test_unknown_notice_survives_a_cut_before_its_first_write() {
    store::MemFs mem;
    Box box("unknown-notice", false, &mem);
    box.host.speak_muse();
    if (!box.open_engine() || !box.add_ai("wren") || !box.add_ai("ivy")) { CHECK(false); return; }
    const auto sid = box.open_session("wren", "main", (box.dir / "wren").string(), dr::Harness::Muse);
    std::uint64_t sender = 0;
    if (sid.empty() || !box.eng->bus().open_session("ivy", sender, "main", "local", true).ok) {
        CHECK(false);
        return;
    }
    CHECK(box.eng->bus().set_duty("wren", bus::Duty::On).ok);
    box.settle();
    CHECK(!box.eng->drivers().driver_not_ready(sid));
    const auto recipient = std::stoull(sid);
    constexpr auto body = "UNKNOWN-ORIGINAL-DO-NOT-RETRY";
    std::string id;
    {
        // Reconcile a previous attempt through the real bus and store. Only the
        // previous driver's answer is a stand-in. The live engine owns the notice.
        struct Ambiguous : bus::WakeSink {
            bus::WakeDeliveryOutcome deliver(const bus::WakeDeliveryRequest&) override { return {}; }
            ReconcileProbe probe_attempt(std::uint64_t, std::uint64_t, const std::string&) override {
                return ReconcileProbe::MayHaveAccepted;
            }
        } sink;
        engine::A2StoreBusBackend backend(box.eng->store());
        bus::BuiltinSecretScanner scanner;
        bus::BusEngine previous(backend, box.clock, scanner, sink);
        const auto sent = previous.send(bus::SendRequest{sender, {}, "wren", "original", body, {}, {}});
        if (!sent.status.ok || sent.message_id.empty()) { CHECK(false); return; }
        id = sent.message_id;
        CHECK(previous.dispatch_session(recipient).attempted_messages == 1);
        CHECK(previous.on_driver_exit(recipient).ok);
    }
    const auto sender_status = [&] { return box.eng->bus().delivery_status("ivy", id); };
    const auto unknown = sender_status();
    CHECK(unknown.rfind("UNKNOWN:", 0) == 0);
    CHECK(box.eng->drivers().set_model_or_effort(sid, true, "model-b").is_ok());
    box.host.hold_muse_model(true);
    const auto first = box.host.writes().size();
    (void)box.eng->bus().dispatch_all();
    CHECK(box.count_from(first, "session/setModel") == 1);
    CHECK(box.count_from(first, "turn/start") == 0);
    CHECK(box.eng->drivers().session(sid)->open_turn_is_peer);
    box.host.hold_muse_model(false);
    for (int cut = 0; cut < 2; ++cut) {
        mem.kill();
        box.eng.reset();
        mem.clean_reboot();
        box.eng = std::make_unique<engine::UnifiedServerEngine>(box.cfg);
        if (!box.eng->open(true, nullptr).ok()) { CHECK(false); return; }
        CHECK(sender_status() == unknown);
    }
    box.settle();
    CHECK(box.count_from(first, "message " + id + " from ivy") == 1);
    CHECK(box.count_from(first, "may or may not have reached you") == 1);
    CHECK(box.count_from(first, body) == 0);
    CHECK(box.count_from(first, "turn/start") == 1);
    CHECK(sender_status() == unknown);
}

// The model ACK releases an already accepted peer prompt. The write failure's evidence, not its words,
// decides whether the session may retry the original attempt as a first delivery. A write that
// throws after forwarding gets a marked replay only if a server cut interrupts its turn.
void test_muse_deferred_peer_write_recovers_only_when_unwritten() {
    constexpr auto body = "MAIL-MUSE-DEFERRED-WRITE";
    enum class Failure { Unwritten, Uncertain, ThrowBeforeDriverExit, ThrowBeforeServerCut };
    for (const auto mode : {Failure::Unwritten, Failure::Uncertain,
                            Failure::ThrowBeforeDriverExit, Failure::ThrowBeforeServerCut}) {
        const bool definitely_unwritten = mode == Failure::Unwritten;
        const bool power_cut = mode == Failure::ThrowBeforeServerCut;
        const bool threw = power_cut || mode == Failure::ThrowBeforeDriverExit;
        store::MemFs mem;
        Box box("muse-deferred-write", false, power_cut ? &mem : nullptr);
        box.host.speak_muse();
        if (threw) box.host.throw_after_forwarding_muse_start();
        else box.host.reject_muse_start_after_model_answer(definitely_unwritten);
        if (!box.open_engine() || !box.add_ai("wren") || !box.add_ai("ivy")) { CHECK(false); return; }
        const auto sid = box.open_session("wren", "main", (box.dir / "wren").string(), dr::Harness::Muse);
        if (sid.empty() || box.open_session("ivy", "main", (box.dir / "ivy").string()).empty()) {
            CHECK(false);
            return;
        }
        CHECK(box.eng->bus().set_duty("wren", bus::Duty::On).ok);
        box.settle();
        CHECK(!box.eng->drivers().driver_not_ready(sid));
        CHECK(box.eng->drivers().set_model_or_effort(sid, true, "model-b").is_ok());
        box.host.hold_muse_model(true);

        const auto first = box.host.writes().size();
        const auto id = mid_of(box.eng->handle_rpc(
            "ivy", std::string(R"({"op":"bus.send","to":"wren","subject":"model","body":")") + body + R"("})"));
        CHECK(!id.empty());
        box.settle();
        const auto receipt = [&] {
            const auto state = box.eng->bus().snapshot();
            const auto it = std::find_if(state.messages.begin(), state.messages.end(),
                                         [&](const auto& message) { return message.id == id; });
            CHECK(it != state.messages.end());
            return it == state.messages.end() ? bus::BusMessage{} : *it;
        };
        const auto accepted = receipt();
        CHECK(accepted.stage == bus::MessageStage::Delivered && accepted.attempt != 0 && !accepted.given_again);
        const auto* waiting = box.eng->drivers().session(sid);
        CHECK(waiting && waiting->open_turn != 0 && waiting->open_turn_is_peer);
        CHECK(waiting && waiting->unwritten_turn_gives == std::vector<std::uint64_t>{accepted.attempt});
        CHECK(box.count_from(first, body) == 0);
        if (!box.host.answer_muse_model()) { CHECK(false); return; }

        // A single poll lets us read the committed owner before a replacement can drain its queue.
        CHECK(box.eng->drivers().poll_session(sid, 0, box.clock.now_ms()).is_ok());
        CHECK(box.host.rejected_muse_start().find(body) != std::string::npos);
        CHECK(box.count_from(first, body) == (threw ? 1 : 0));
        CHECK(!saw_marked_replay(box, first, body));
        CHECK(receipt() == accepted);
        const auto record = box.eng->store().get(dr::DriverSessionManager::kSessionKind, sid);
        if (!record) { CHECK(false); return; }
        dr::SessionRecords records(box.eng->store());
        dr::SessionSnapshot saved;
        bool move_over = false;
        if (!records.load(*record, saved, move_over).is_ok()) { CHECK(false); return; }
        const auto owns_attempt = [&](const auto& queued) { return queued.give == accepted.attempt; };
        CHECK(std::count_if(saved.queue.begin(), saved.queue.end(), owns_attempt) == (definitely_unwritten ? 1 : 0));
        if (definitely_unwritten) {
            CHECK(saved.open_turn == 0 && saved.turn_gives.empty() && saved.unwritten_turn_gives.empty());
            CHECK(saved.cut_gives.empty() && saved.unwritten_cut_gives.empty());
            const auto queued = std::find_if(saved.queue.begin(), saved.queue.end(), owns_attempt);
            if (queued != saved.queue.end()) {
                CHECK(queued->is_peer && !queued->is_wake && queued->text.find(body) != std::string::npos);
                CHECK(queued->text.find(kAgain) == std::string::npos);
            }
        }

        const auto after_failure = box.host.writes().size();
        if (threw) {
            // The acknowledged attempt belonged to the possibly-read turn when the write threw.
            CHECK(saved.open_turn != 0 && saved.opening_give == accepted.attempt);
            CHECK(saved.turn_gives == std::vector<std::uint64_t>{accepted.attempt});
            CHECK(saved.unwritten_turn_gives.empty() && saved.queue.empty());
        }
        if (power_cut) {
            // Cut before another driver poll can commit its exit.
            mem.kill();
            box.eng.reset();
            mem.clean_reboot();
            box.eng = std::make_unique<engine::UnifiedServerEngine>(box.cfg);
            if (!box.eng->open(true, nullptr).ok()) { CHECK(false); return; }
        } else if (threw) {
            CHECK(box.eng->drivers().poll_session(sid, 0, box.clock.now_ms()).is_ok());
            const auto* reset = box.eng->drivers().session(sid);
            CHECK(reset && !reset->driver_alive && reset->open_turn == 0 && reset->turn_gives.empty());
            CHECK(reset && reset->cut_gives.empty() && reset->unwritten_cut_gives.empty());
        }

        for (int i = 0; i < 12; ++i) {
            box.clock.advance(1'000);
            box.settle();
        }
        if (definitely_unwritten) {
            const auto* sent = box.eng->drivers().session(sid);
            CHECK(sent && sent->open_turn_is_peer && sent->queue.empty());
            CHECK(sent && sent->turn_gives == std::vector<std::uint64_t>{accepted.attempt});
            CHECK(box.count_from(first, "\"method\":\"initialize\"") == 1);
            CHECK(box.count_from(first, "\"method\":\"turn/start\"") == 1);
            CHECK(box.count_from(first, body) == 1 && !saw_marked_replay(box, first, body));
        } else if (power_cut) {
            CHECK(box.count_from(after_failure, body) == 1 && saw_marked_replay(box, after_failure, body));
            const auto& writes = box.host.writes();
            const auto begin = writes.begin() + static_cast<std::ptrdiff_t>(after_failure);
            CHECK(std::any_of(begin, writes.end(), [&](const auto& line) {
                return line.find(id) != std::string::npos && marked_replay(line, body);
            }));
            CHECK(box.count_from(after_failure, "The session was interrupted. Please continue") == 0);
            const auto replayed = receipt();
            CHECK(replayed.stage == bus::MessageStage::Delivered && replayed.given_again &&
                  replayed.attempt != 0 && replayed.attempt != accepted.attempt);
            box.host.inner().enqueue_stdout_all(
                R"({"method":"turn/completed","params":{"sessionId":"cut-mail-muse","turnId":"fixture-mail-turn","terminal":"completed"}})");
            box.settle();
            const auto* done = box.eng->drivers().session(sid);
            CHECK(done && done->open_turn == 0 && done->queue.empty());
            CHECK(box.count_from(after_failure, body) == 1);
        } else {
            CHECK(box.count_from(after_failure, body) == 0);
            CHECK(!box.eng->drivers().has_queued_bus_attempt(accepted.attempt));
        }
        if (!power_cut) CHECK(receipt() == accepted);
    }
}

// A clean exit before the model answer leaves the peer opener unwritten, even when recovery is already due.
void test_idle_muse_exit_before_model_answer_keeps_the_peer_opener() {
    constexpr auto body = "MAIL-MUSE-IDLE-EXIT-BEFORE-MODEL-ANSWER";
    constexpr auto go_on = "The session was interrupted. Please continue";
    for (const std::uint64_t delay_ms : {0, 5'000}) {
        Box box("muse-idle-exit", false);
        box.host.speak_muse();
        if (!box.open_engine() || !box.add_ai("wren") || !box.add_ai("ivy")) { CHECK(false); return; }
        const auto sid = box.open_session("wren", "main", (box.dir / "wren").string(), dr::Harness::Muse);
        if (sid.empty()) { CHECK(false); return; }
        CHECK(box.eng->bus().set_duty("wren", bus::Duty::On).ok);
        box.settle();
        CHECK(!box.eng->drivers().driver_not_ready(sid));
        CHECK(box.eng->drivers().set_model_or_effort(sid, true, "model-b").is_ok());
        box.host.hold_muse_model(true);

        const auto first = box.host.writes().size();
        const auto id = mid_of(box.eng->handle_rpc(
            "ivy", std::string(R"({"op":"bus.send","to":"wren","subject":"model","body":")") + body + R"("})"));
        CHECK(!id.empty());
        box.settle();
        const auto receipt = [&] {
            const auto state = box.eng->bus().snapshot();
            const auto it = std::find_if(state.messages.begin(), state.messages.end(),
                                         [&](const auto& message) { return message.id == id; });
            CHECK(it != state.messages.end());
            return it == state.messages.end() ? bus::BusMessage{} : *it;
        };
        const auto accepted = receipt();
        CHECK(accepted.stage == bus::MessageStage::Delivered && accepted.attempt != 0 && !accepted.given_again);
        const auto* pending = box.eng->drivers().session(sid);
        if (!pending) { CHECK(false); return; }
        const auto waiting_turn = pending->open_turn;
        const auto old_pid = pending->last_driver_pid;
        CHECK(waiting_turn != 0 && old_pid != 0 && pending->open_turn_is_peer && pending->child_count == 0);
        CHECK(pending->unwritten_turn_gives == std::vector<std::uint64_t>{accepted.attempt});
        CHECK(box.count_from(first, "\"method\":\"session/setModel\"") == 1);
        CHECK(box.count_from(first, "\"method\":\"turn/start\"") == 0);
        CHECK(box.host.inner().running() == 1);
        const auto initial_spawns = box.host.inner().spawned_specs().size();

        // The harness exits on its own, with complete EOF and no model answer to release the prompt.
        box.host.inner().exit_all(0);
        if (delay_ms != 0) box.clock.advance(dr::DriverSessionManager::kCodexBootStepTimeoutMs);
        CHECK(box.eng->drivers().poll_session(sid, 0, box.clock.now_ms()).is_ok());
        CHECK(box.host.inner().spawned_specs().size() == initial_spawns);
        const auto record = box.eng->store().get(dr::DriverSessionManager::kSessionKind, sid);
        if (!record) { CHECK(false); return; }
        dr::SessionRecords records(box.eng->store());
        dr::SessionSnapshot saved;
        bool move_over = false;
        if (!records.load(*record, saved, move_over).is_ok()) { CHECK(false); return; }
        CHECK(saved.open_turn == 0 && !saved.durable_live && !saved.go_on_owed);
        CHECK(saved.last_error_code == "driver_exit");
        CHECK(saved.turn_gives.empty() && saved.unwritten_turn_gives.empty());
        CHECK(saved.cut_gives.empty() && saved.unwritten_cut_gives.empty());
        CHECK(saved.queue.size() == 1);
        if (saved.queue.size() == 1) {
            const auto& queued = saved.queue.front();
            CHECK(queued.give == accepted.attempt && queued.is_peer && !queued.is_wake && !queued.timer_only);
            CHECK(queued.text.find(body) != std::string::npos && queued.text.find(kAgain) == std::string::npos);
        }
        CHECK(receipt() == accepted);
        CHECK(box.count_from(first, body) == 0);
        CHECK(box.host.inner().running() == 0);

        // The next eligible driver poll must be the first chance to start again.
        box.host.hold_muse_model(false);
        if (delay_ms != 0) box.clock.advance(delay_ms);
        CHECK(box.eng->drivers().poll_session(sid, 0, box.clock.now_ms()).is_ok());
        CHECK(box.host.inner().spawned_specs().size() == initial_spawns + 1);
        for (int i = 0; i < dr::muse_answers::kStartPolls; ++i) box.settle();
        const auto* sent = box.eng->drivers().session(sid);
        if (!sent) { CHECK(false); return; }
        CHECK(sent->open_turn > waiting_turn && sent->open_turn_is_peer && sent->queue.empty());
        CHECK(sent->last_driver_pid != 0 && sent->last_driver_pid != old_pid);
        CHECK(box.host.inner().spawned_specs().size() == initial_spawns + 1);
        CHECK(sent->turn_gives == std::vector<std::uint64_t>{accepted.attempt});
        CHECK(sent->unwritten_turn_gives.empty() && !sent->go_on_owed);
        CHECK(receipt() == accepted);
        CHECK(box.count_from(first, "\"method\":\"turn/start\"") == 1);
        CHECK(box.count_from(first, body) == 1 && !saw_marked_replay(box, first, body));
        CHECK(box.count_from(first, go_on) == 0);
    }
}

// Cold recovery moves the unwritten steer to the session queue without another bus handoff.
void test_mail_steered_behind_an_unwritten_person_prompt_survives_two_cuts() {
    constexpr auto person = "PERSON-BEFORE-STEER";
    constexpr auto body = "MAIL-STEERED-BEFORE-FIRST-WRITE";
    constexpr auto fresh = "FRESH-MAIL-AFTER-REOPEN";
    constexpr auto later = "PERSON-AFTER-STEER";
    constexpr auto result = R"({"type":"result","subtype":"success","is_error":false})";
    store::MemFs mem;
    Box box("claude-cut-before-write", false, &mem);
    if (!box.open_engine() || !box.add_ai("wren") || !box.add_ai("ivy")) { CHECK(false); return; }
    const auto install_claude_token = [&] {
        box.eng->drivers().set_claude_token_source([](const dr::SessionConfig&, int& fd) {
            return engine::claude_token_pipe("made-up-sign-in-not-real", fd);
        });
    };
    install_claude_token();
    const auto sid = box.open_session("wren", "main", (box.dir / "wren").string(),
                                      dr::Harness::Claude, "fixture-claude");
    if (sid.empty()) { CHECK(false); return; }
    CHECK(box.eng->bus().set_duty("wren", bus::Duty::On).ok);
    const auto out = [&](const char* line) {
        box.host.inner().enqueue_stdout_all(line);
        CHECK(box.eng->drivers().poll_session(sid, 0, box.clock.now_ms()).is_ok());
    };
    // Hold Claude's own wake until the person opens a turn. No stop is lifted here.
    CHECK(submit_window_prompt(*box.eng, box.seq, sid, "start a background agent"));
    out(R"({"type":"system","subtype":"task_started","task_id":"bg1","run_id":"r1","task_type":"local_agent","is_backgrounded":true,"description":"audit"})");
    out(result);
    CHECK(submit_window_prompt(*box.eng, box.seq, sid, "throttled"));
    out(R"({"type":"rate_limit_event","rate_limit_info":{"status":"rejected","rateLimitType":"overage_window","resetsAt":1796004000}})");
    out(R"({"type":"result","subtype":"error_during_execution","is_error":true,"result":"rate limited"})");
    out(R"({"type":"system","subtype":"task_notification","task_id":"bg1","run_id":"r1","status":"completed","summary":"found two"})");
    out(R"({"type":"assistant","message":{"id":"own","content":[{"type":"text","text":"HELD-OWN"}]}})");
    CHECK(!box.eng->drivers().session(sid)->held_wake.empty());
    box.clock.advance(4'000'001);
    CHECK(submit_window_prompt(*box.eng, box.seq, sid, person));
    const auto* waiting = box.eng->drivers().session(sid);
    CHECK(waiting && waiting->deferred_person_prompt && !waiting->deferred_person_prompt->resumes_stopped_session);
    if (box.open_session("ivy", "main", (box.dir / "ivy").string()).empty()) { CHECK(false); return; }
    const auto send = [&](const char* text) {
        auto id = mid_of(box.eng->handle_rpc(
            "ivy", std::string(R"({"op":"bus.send","to":"wren","subject":"hello","body":")") + text + R"("})"));
        CHECK(!id.empty());
        box.settle();
        return id;
    };
    const auto id = send(body);
    CHECK(box.eng->bus().delivery_status("ivy", id).find("DELIVERED") != std::string::npos);
    const auto& unwritten = box.eng->drivers().session(sid)->unwritten_turn_gives;
    CHECK(unwritten.size() == 1);
    if (unwritten.size() != 1) return;
    const auto attempt = unwritten.front();
    CHECK(attempt != 0 && !box.eng->drivers().has_queued_bus_attempt(attempt));
    CHECK(submit_window_prompt(*box.eng, box.seq, sid, later));
    for (int cut = 0; cut < 2; ++cut) {
        CHECK(box.count_from(0, person) == 0 && box.count_from(0, body) == 0 && box.count_from(0, later) == 0);
        mem.kill();
        box.eng.reset();
        mem.clean_reboot();
        box.eng = std::make_unique<engine::UnifiedServerEngine>(box.cfg);
        if (!box.eng->open(true, nullptr).ok()) { CHECK(false); return; }
        install_claude_token();
        const auto* saved = box.eng->drivers().session(sid);
        CHECK(saved && saved->unwritten_cut_gives.empty() && saved->cut_gives.empty());
        if (!saved) return;
        CHECK(std::count_if(saved->queue.begin(), saved->queue.end(), [&](const auto& queued) {
            return queued.give == attempt && queued.text.find(body) != std::string::npos;
        }) == 1);
    }
    (void)box.eng->tick_bus();  // the original receipt must not cause a second handoff
    box.settle();
    const auto* recovered = box.eng->drivers().session(sid);
    if (recovered && recovered->open_turn_is_wake) out(result);
    CHECK(box.count_from(0, person) == 1 && box.count_from(0, body) == 0);
    // Send while the restored person turn is open. The original steer is
    // already delivered to the queue, but has not reached Claude yet.
    CHECK(box.eng->bus().set_duty("wren", bus::Duty::On).ok);
    const auto fresh_id = send(fresh);
    CHECK(box.eng->bus().delivery_status("ivy", fresh_id).find("QUEUED") != std::string::npos);
    CHECK(box.count_from(0, fresh) == 0 && box.count_from(0, body) == 0);
    CHECK(box.eng->drivers().has_queued_bus_attempt(attempt));
    out(result);
    box.settle();
    CHECK(box.count_from(0, body) == 1 && box.count_from(0, later) == 0);
    CHECK(box.count_from(0, fresh) == 1);
    bool saw_original = false;
    std::string fresh_uuid;
    for (const auto& line : box.host.writes()) {
        if (line.find(fresh) != std::string::npos) {
            CHECK(saw_original);
            dr::JsonValue frame;
            CHECK(dr::parse_json(line, frame).is_ok());
            fresh_uuid = frame.get_str("uuid").value_or("");
        }
        if (line.find(body) == std::string::npos) continue;
        saw_original = true;
        CHECK(line.find(id) != std::string::npos && line.find(kAgain) == std::string::npos);
        CHECK(line.find(body, line.find(body) + 1) == std::string::npos);
    }
    CHECK(box.eng->bus().delivery_status("ivy", id).find("DELIVERED") != std::string::npos);
    CHECK(box.eng->bus().delivery_status("ivy", fresh_id).find("DELIVERED") != std::string::npos);
    CHECK(!fresh_uuid.empty());
    const auto ack = std::string(R"({"type":"result","subtype":"success","is_error":false,"user_message_uuid":")") +
                     fresh_uuid + R"("})";
    out(ack.c_str());
    box.settle();
    CHECK(box.count_from(0, fresh) == 1);
    CHECK(box.count_from(0, person) == 1 && box.count_from(0, body) == 1 && box.count_from(0, later) == 1);
}

// A self-wake opens the turn, alone or with peer mail. The mail cannot stand in for the interrupted wake.
void test_a_cut_turns_wake_is_not_given_again(bool mixed_opener) {
    store::MemFs mem;
    Box box("cutwake", false, &mem);
    if (!box.open_engine()) { CHECK(false); return; }
    CHECK(box.add_ai("wren"));
    CHECK(box.add_ai("ivy"));
    const std::string a = box.open_session("wren", "main", (box.dir / "wren").string());
    CHECK(!box.open_session("ivy", "main", (box.dir / "ivy").string()).empty());
    CHECK(!a.empty());
    if (a.empty()) return;
    bus::ScheduleRequest wake;
    wake.from_session = std::strtoull(a.c_str(), nullptr, 10);
    wake.to = "wren";
    wake.subject = "later";
    wake.body = "OWN-WAKE";
    wake.in = "5m";
    const auto scheduled = box.eng->bus().schedule(wake);
    CHECK(scheduled.status.ok);
    const auto send_peer_mail = [&] {
        return mid_of(box.eng->handle_rpc("ivy",
            R"({"op":"bus.send","to":"wren","subject":"hello","body":"MAIL-INTO-THE-WAKE"})"));
    };
    std::string mail;
    if (mixed_opener) {
        CHECK(box.eng->bus().set_duty("wren", bus::Duty::Off).ok);
        mail = send_peer_mail();
    }
    box.clock.advance(6 * 60 * 1000);
    box.settle();
    if (mixed_opener) {
        CHECK(box.count_from(0, "OWN-WAKE") == 0 && box.count_from(0, "MAIL-INTO-THE-WAKE") == 0);
        CHECK(box.eng->bus().set_duty("wren", bus::Duty::On).ok);
        box.settle();
    }
    const auto turn = box.eng->drivers().session(a)->open_turn;
    CHECK(box.count_from(0, "OWN-WAKE") == 1 && turn != 0);
    if (mixed_opener) {
        const auto opening = box.eng->drivers().session(a)->opening_give;
        const auto state = box.eng->bus().snapshot();
        const auto timer_id = scheduled.id + "@" + std::to_string(scheduled.due_at_ms);
        CHECK(opening != 0 && std::count_if(state.messages.begin(), state.messages.end(), [&](const auto& row) {
            return (row.id == timer_id || row.id == mail) && row.attempt == opening &&
                   row.stage == bus::MessageStage::Delivered;
        }) == 2);
        CHECK(std::any_of(box.host.writes().begin(), box.host.writes().end(), [&](const auto& line) {
            return line.find("MAIL-INTO-THE-WAKE") != std::string::npos &&
                   line.find("OWN-WAKE") < line.find("MAIL-INTO-THE-WAKE");
        }));
    } else {
        CHECK(box.eng->drivers().session(a)->turn_gives.empty());
        mail = send_peer_mail();
    }
    CHECK(!mail.empty());
    box.settle();
    CHECK(box.eng->drivers().session(a)->open_turn == turn);
    CHECK(box.eng->drivers().session(a)->turn_gives.size() == 1);
    CHECK(box.count_from(0, "MAIL-INTO-THE-WAKE") == 1);

    mem.kill();
    box.eng.reset();
    mem.clean_reboot();
    box.eng = std::make_unique<engine::UnifiedServerEngine>(box.cfg);
    if (!box.eng->open(true, nullptr).ok()) { CHECK(false); return; }
    const auto& queue = box.eng->drivers().session(a)->queue;
    CHECK(!queue.empty() && queue.front().is_wake);
    CHECK(box.eng->bus().delivery_status("ivy", mail).find("nexus gives it again") != std::string::npos);
    const auto from = box.host.writes().size();
    box.settle();
    CHECK(box.count_from(from, "MAIL-INTO-THE-WAKE") == 0);
    const auto recovery = box.eng->drivers().session(a)->open_turn;
    if (recovery != 0) box.done(recovery);
    box.settle();
    CHECK(box.count_from(from, "The session was interrupted. Please continue") == 1);
    CHECK(box.count_from(from, "OWN-WAKE") == 0);
    CHECK(box.count_from(from, "MAIL-INTO-THE-WAKE") == 1);
    CHECK(saw_marked_replay(box, from, "MAIL-INTO-THE-WAKE"));
}

enum class MuseSelfTimerInterruption { PersonStop, DriverExit, ServerPowerCuts };

// A timer waiting for Muse's first prompt write remains a timer across an interruption.
void test_muse_timer_waiting_for_model(MuseSelfTimerInterruption interruption) {
    constexpr auto timer_body = "MUSE-MODEL-WAIT-SELF-TIMER";
    constexpr auto resume_body = "MUSE-PERSON-RESUMES";
    const bool cold = interruption == MuseSelfTimerInterruption::ServerPowerCuts;
    store::MemFs mem;
    Box box("muse-timer", false, cold ? &mem : nullptr);
    box.host.speak_muse();
    box.host.hold_muse_model(true);
    if (!box.open_engine() || !box.add_ai("wren")) { CHECK(false); return; }

    std::uint64_t bus_sid = 0;
    if (!box.eng->bus().open_session("wren", bus_sid, "main", "local", true).ok) { CHECK(false); return; }
    const std::string sid = std::to_string(bus_sid);
    dr::SessionConfig cfg;
    cfg.session_id = sid;
    cfg.ai_name = "wren";
    cfg.harness = dr::Harness::Muse;
    cfg.binary = "/bin/sh";
    cfg.project_dir = (box.dir / "work/wren").string();
    cfg.account_home = (box.dir / "harness/muse/wren").string();
    cfg.include_project_tools = false;
    std::filesystem::create_directories(cfg.project_dir);
    std::filesystem::create_directories(cfg.account_home);
    if (const auto created = box.eng->drivers().create_or_update_session(cfg); !created.is_ok()) {
        std::fprintf(stderr, "could not create fixture session: %s\n", created.message().c_str());
        CHECK(false);
        return;
    }
    if (const auto started = box.eng->drivers().start_driver(sid); !started.is_ok()) {
        std::fprintf(stderr, "could not start fixture driver: %s\n", started.message().c_str());
        CHECK(false);
        return;
    }
    box.sessions.push_back(sid);
    for (int i = 0; i < dr::muse_answers::kStartPolls; ++i) box.settle();
    CHECK(!box.eng->drivers().driver_not_ready(sid));
    CHECK(box.eng->drivers().set_model_or_effort(sid, true, "muse-wonder-1.0").is_ok());

    bus::ScheduleRequest timer;
    timer.from_session = bus_sid;
    timer.to = "wren";
    timer.subject = "self timer";
    timer.body = timer_body;
    timer.in = "5m";
    CHECK(box.eng->bus().schedule(timer).status.ok);
    box.clock.advance(6 * 60 * 1000);
    box.settle();
    const auto bus_state = box.eng->bus().snapshot();
    const auto occurrence = std::find_if(bus_state.messages.begin(), bus_state.messages.end(), [&](const auto& message) {
        return message.from_timer && message.from_session == bus_sid && message.body == timer_body;
    });
    CHECK(occurrence != bus_state.messages.end() && occurrence->stage == bus::MessageStage::Delivered);
    CHECK(box.eng->drivers().session(sid)->open_turn != 0);
    CHECK(box.count_from(0, "session/setModel") == 1);
    CHECK(box.count_from(0, "turn/start") == 0);

    if (cold) {
        if (occurrence == bus_state.messages.end()) return;
        CHECK(occurrence->attempt != 0 && !occurrence->given_again);
        const auto check_original_receipt = [&] {
            const auto after = box.eng->bus().snapshot();
            CHECK(std::count_if(after.messages.begin(), after.messages.end(), [&](const auto& message) {
                return message.from_timer && message.from_session == bus_sid && message.body == timer_body;
            }) == 1);
            const auto same = std::find_if(after.messages.begin(), after.messages.end(), [&](const auto& message) {
                return message.id == occurrence->id;
            });
            CHECK(same != after.messages.end() && *same == *occurrence);
        };
        const auto cut_and_reopen = [&] {
            mem.kill();
            box.eng.reset();
            mem.clean_reboot();
            box.eng = std::make_unique<engine::UnifiedServerEngine>(box.cfg);
            return box.eng->open(/*is_restart_recovery=*/true, /*live_drivers=*/nullptr).ok();
        };

        // The old Muse process has taken the model request but has not been sent the timer.
        box.host.hold_muse_model(false);
        if (!cut_and_reopen()) { CHECK(false); return; }
        box.settle();
        CHECK(box.count_from(0, "turn/start") == 1);
        CHECK(box.count_from(0, "The session was interrupted. Please continue") == 0);
        CHECK(box.count_from(0, "this message is given to you again") == 0);
        check_original_receipt();
        const auto sent = box.count_from(0, timer_body);
        CHECK(sent == 1);
        if (sent != 1) return;
        const auto* reopened = box.eng->drivers().session(sid);
        CHECK(reopened && reopened->open_turn != 0 && reopened->queue.empty());

        // Cut again after the first prompt write but before the turn completes.
        if (!cut_and_reopen()) { CHECK(false); return; }
        box.settle();
        CHECK(box.count_from(0, timer_body) == 1);
        check_original_receipt();
        return;
    }

    if (interruption == MuseSelfTimerInterruption::DriverExit) {
        box.host.inner().exit_all(1);
        CHECK(box.eng->drivers().poll_session(sid, 0, box.clock.now_ms()).is_ok());
        const auto* cut = box.eng->drivers().session(sid);
        CHECK(cut->open_turn == 0 && cut->queue.size() == 1);
        CHECK(cut->turn_gives.empty() && cut->unwritten_turn_gives.empty());
        if (!cut->queue.empty()) {
            const auto& queued = cut->queue.front();
            CHECK(queued.timer_only && queued.give == 0);
            CHECK(queued.text.find(timer_body) != std::string::npos);
        }
        box.host.hold_muse_model(false);
        for (int i = 0; i < 12; ++i) {
            box.clock.advance(1000);
            box.settle();
        }
        CHECK(box.count_from(0, timer_body) == 1);
        CHECK(box.count_from(0, "turn/start") == 1);
        const auto after = box.eng->bus().snapshot();
        CHECK(std::count_if(after.messages.begin(), after.messages.end(), [&](const auto& message) {
            return message.from_timer && message.body == timer_body;
        }) == 1);
        if (occurrence != bus_state.messages.end()) {
            const auto same = std::find_if(after.messages.begin(), after.messages.end(), [&](const auto& message) {
                return message.id == occurrence->id;
            });
            CHECK(same != after.messages.end() && same->stage == bus::MessageStage::Delivered);
        }
        return;
    }

    CHECK(submit_window_prompt(*box.eng, box.seq, sid, "/stop"));
    box.settle();
    CHECK(box.eng->drivers().session(sid)->stopped_by_person);
    CHECK(box.eng->drivers().session(sid)->queue.empty());
    CHECK(box.host.answer_muse_model());
    box.settle();
    CHECK(box.eng->drivers().session(sid)->open_turn == 0);
    CHECK(box.count_from(0, timer_body) == 0);

    CHECK(!box.eng->drivers().session(sid)->driver_alive);
    CHECK(submit_window_prompt(*box.eng, box.seq, sid, resume_body));
    for (int i = 0; i < 4; ++i) box.settle();    // a fresh host opens the conversation first
    CHECK(box.count_from(0, resume_body) == 1);
    box.host.inner().enqueue_stdout_all(
        R"({"method":"turn/completed","params":{"sessionId":"cut-mail-muse","turnId":"fixture-mail-turn","terminal":"completed"}})");
    box.settle();
    CHECK(box.eng->drivers().session(sid)->queue.empty());
    CHECK(box.count_from(0, "turn/start") == 1);
    CHECK(box.count_from(0, timer_body) == 0);
}

enum class MuseWakeInterruption { StopWhileWaiting, ExitBeforeStop, ServerPowerCut, MixedImmediate, MixedParked };

void test_unwritten_external_wake_survives(MuseWakeInterruption interruption) {
    constexpr auto timer_body = "EXTERNAL-WAKE-WAITING-FOR-MUSE";
    constexpr auto self_body = "SELF-WAKE-IN-MIXED-DELIVERY";
    constexpr auto resume_body = "PERSON-RESUMES-BEFORE-EXTERNAL-WAKE";
    const bool cold = interruption == MuseWakeInterruption::ServerPowerCut;
    const bool immediate = interruption == MuseWakeInterruption::MixedImmediate;
    const bool mixed = immediate || interruption == MuseWakeInterruption::MixedParked;
    store::MemFs mem;
    Box box("external-muse-wake", false, cold ? &mem : nullptr);
    box.host.speak_muse();
    box.host.hold_muse_model(!immediate);
    if (!box.open_engine() || !box.add_ai("wren") || !box.add_ai("ivy")) { CHECK(false); return; }
    const auto sid = box.open_session("wren", "main", (box.dir / "work/wren").string(), dr::Harness::Muse);
    std::uint64_t sender = 0;
    if (sid.empty() || !box.eng->bus().open_session("ivy", sender, "main", "local", true).ok) {
        CHECK(false);
        return;
    }
    for (int i = 0; i < dr::muse_answers::kStartPolls; ++i) box.settle();
    CHECK(box.eng->drivers().session(sid)->driver_alive);
    CHECK(box.eng->drivers().session(sid)->open_turn == 0);
    CHECK(!box.eng->drivers().driver_not_ready(sid));
    if (!immediate) CHECK(box.eng->drivers().set_model_or_effort(sid, true, "muse-wonder-1.0").is_ok());

    bus::ScheduleRequest timer;
    timer.from_session = sender;
    timer.to = "wren";
    timer.subject = "External one-shot wake";
    timer.body = timer_body;
    timer.in = "5m";
    const auto scheduled = box.eng->bus().schedule(timer);
    if (!scheduled.status.ok || scheduled.id.empty()) { CHECK(false); return; }
    CHECK(scheduled.every_ms == 0);
    const auto occurrence_id = scheduled.id + "@" + std::to_string(scheduled.due_at_ms);
    std::string self_id;
    if (mixed) {
        const auto self = box.eng->bus().schedule(bus::ScheduleRequest{
            std::stoull(sid), {}, "wren", "Self one-shot wake", self_body, "", "6m", "", ""});
        if (!self.status.ok || self.id.empty()) { CHECK(false); return; }
        self_id = self.id + "@" + std::to_string(self.due_at_ms);
    }
    box.clock.advance((mixed ? 8 : 6) * 60 * 1000);
    box.settle();
    const auto before = box.eng->bus().snapshot();
    const auto occurrence = std::find_if(before.messages.begin(), before.messages.end(), [&](const auto& message) {
        return message.id == occurrence_id;
    });
    CHECK(occurrence != before.messages.end() && occurrence->from_timer && occurrence->from_session == sender &&
          occurrence->from_ai == "ivy" && occurrence->to_ai == "wren");
    if (mixed) {
        const auto self = std::find_if(before.messages.begin(), before.messages.end(), [&](const auto& message) {
            return message.id == self_id;
        });
        if (self == before.messages.end() || occurrence == before.messages.end()) { CHECK(false); return; }
        CHECK(occurrence->stage == bus::MessageStage::Delivered && occurrence->attempt != 0);
        if (immediate) {
            CHECK(self->stage == bus::MessageStage::Delivered && self->attempt == occurrence->attempt);
            CHECK(box.count_from(0, "session/setModel") == 0);
            CHECK(box.count_from(0, "turn/start") == 1);
            const auto& writes = box.host.writes();
            const auto sent = std::find_if(writes.begin(), writes.end(), [](const auto& line) {
                return line.find("turn/start") != std::string::npos;
            });
            CHECK(sent != writes.end() && sent->find(self_body) != std::string::npos &&
                  sent->find(timer_body) < sent->find(self_body));
            return;
        }
        CHECK(self->stage != bus::MessageStage::Delivered && self->attempt == 0);
    }
    CHECK(box.eng->drivers().session(sid)->open_turn != 0);
    CHECK(box.count_from(0, "session/setModel") == 1);
    CHECK(box.count_from(0, "turn/start") == 0);

    const auto check_original_occurrence = [&] {
        const auto after = box.eng->bus().snapshot();
        CHECK(std::count_if(after.messages.begin(), after.messages.end(), [&](const auto& message) {
            return message.from_session == sender && message.from_timer && message.body == timer_body;
        }) == 1);
        const auto final_occurrence = std::find_if(after.messages.begin(), after.messages.end(), [&](const auto& message) {
            return message.id == occurrence_id;
        });
        CHECK(final_occurrence != after.messages.end() && final_occurrence->stage == bus::MessageStage::Delivered &&
              !final_occurrence->given_again);
    };

    if (cold) {
        // Keep the on-disk opener exactly as it was during setModel, without the orderly stop transferring its queue.
        const auto* open = box.eng->drivers().session(sid);
        CHECK(occurrence != before.messages.end() && occurrence->attempt != 0 &&
              open->opening_give == occurrence->attempt &&
              std::find(open->unwritten_turn_gives.begin(), open->unwritten_turn_gives.end(), occurrence->attempt) !=
                  open->unwritten_turn_gives.end());
        mem.kill();
        box.eng.reset();
        mem.clean_reboot();
        box.host.hold_muse_model(false);
        box.eng = std::make_unique<engine::UnifiedServerEngine>(box.cfg);
        if (!box.eng->open(/*is_restart_recovery=*/true, /*live_drivers=*/nullptr).ok()) { CHECK(false); return; }
        box.settle();
        CHECK(box.count_from(0, "turn/start") == 1);
        CHECK(box.count_from(0, timer_body) == 1);
        CHECK(box.count_from(0, "; id " + scheduled.id + ")") == 1);
        CHECK(box.count_from(0, "The session was interrupted. Please continue") == 0);
        CHECK(box.count_from(0, "this message is given to you again") == 0);
        box.host.inner().enqueue_stdout_all(
            R"({"method":"turn/completed","params":{"sessionId":"cut-mail-muse","turnId":"fixture-mail-turn","terminal":"completed"}})");
        box.settle();
        CHECK(box.eng->drivers().session(sid)->open_turn == 0 && box.eng->drivers().session(sid)->queue.empty());
        CHECK(box.count_from(0, "turn/start") == 1);
        check_original_occurrence();
        return;
    }

    if (interruption == MuseWakeInterruption::ExitBeforeStop) {
        box.host.inner().exit_all(1);
        CHECK(box.eng->drivers().poll_session(sid, 0, box.clock.now_ms()).is_ok());
        CHECK(!box.eng->drivers().session(sid)->driver_alive);
        CHECK(box.eng->drivers().session(sid)->open_turn == 0);
    }
    CHECK(submit_window_prompt(*box.eng, box.seq, sid, "/stop"));
    CHECK(box.eng->bus().stopped("wren"));
    CHECK(box.eng->drivers().session(sid)->stopped_by_person);
    if (interruption != MuseWakeInterruption::ExitBeforeStop) {
        CHECK(box.host.answer_muse_model());
        box.settle();
    }
    CHECK(box.count_from(0, timer_body) == 0);
    box.host.hold_muse_model(false);
    if (!box.restart_server()) { CHECK(false); return; }
    box.settle();
    CHECK(box.eng->bus().stopped("wren"));
    CHECK(box.eng->drivers().session(sid)->stopped_by_person);
    CHECK(box.count_from(0, timer_body) == 0);

    CHECK(submit_window_prompt(*box.eng, box.seq, sid, resume_body));
    box.settle();
    CHECK(box.count_from(0, resume_body) == 1);
    CHECK(box.count_from(0, timer_body) == 0);
    box.host.inner().enqueue_stdout_all(
        R"({"method":"turn/completed","params":{"sessionId":"cut-mail-muse","turnId":"fixture-mail-turn","terminal":"completed"}})");
    box.settle();
    CHECK(box.count_from(0, timer_body) == 1);
    if (mixed) {
        CHECK(box.count_from(0, self_body) == 0);
        const auto stopped = box.eng->bus().snapshot();
        CHECK(std::any_of(stopped.messages.begin(), stopped.messages.end(), [&](const auto& message) {
            return message.id == self_id && message.stage == bus::MessageStage::Returned;
        }));
    }
    check_original_occurrence();
}

// The person has replaced an interrupted turn, but its driver has not answered /stop yet.
void test_reopening_after_stop_does_not_resume_the_cancelled_turn() {
    constexpr auto replacement = "PERSON-REPLACES-CANCELLED-TURN";
    Box box("cut-stop-lift", false);
    if (!box.open_engine() || !box.add_ai("wren")) { CHECK(false); return; }
    const auto sid = box.open_session("wren", "main", (box.dir / "wren").string());
    if (sid.empty()) { CHECK(false); return; }
    CHECK(submit_window_prompt(*box.eng, box.seq, sid, "PERSON-CANCELLED-TURN"));
    box.settle();
    const auto turn = box.eng->drivers().session(sid)->open_turn;
    CHECK(turn != 0);
    CHECK(submit_window_prompt(*box.eng, box.seq, sid, "/stop"));
    CHECK(box.eng->drivers().session(sid)->stopped_by_person);
    CHECK(submit_window_prompt(*box.eng, box.seq, sid, replacement));
    const auto* before = box.eng->drivers().session(sid);
    CHECK(before && before->open_turn == turn && !before->stopped_by_person);
    CHECK(before && before->queue.size() == 1 && before->queue.front().resumes_stopped_session &&
          before->queue.front().text == replacement);
    CHECK(box.count_from(0, replacement) == 0);

    const auto from = box.host.writes().size();
    if (!box.restart_server()) { CHECK(false); return; }
    box.settle();
    CHECK(box.count_from(from, replacement) == 1);
    if (const auto open = box.eng->drivers().session(sid)->open_turn; open != 0) box.done(open);
    box.settle();
    CHECK(box.count_from(from, "The session was interrupted. Please continue") == 0);
    CHECK(box.count_from(0, replacement) == 1);
}

// Stopped by the person in that turn: the mail waits for the person's prompt, through the restart.
void test_a_stopped_ais_cut_mail_waits() {
    Box box("cutstop", false);
    if (!box.open_engine()) { CHECK(false); return; }
    CHECK(box.add_ai("wren"));
    CHECK(box.add_ai("ivy"));
    const std::string a = box.open_session("wren", "main", (box.dir / "wren").string());
    CHECK(!box.open_session("ivy", "main", (box.dir / "ivy").string()).empty());
    CHECK(!mid_of(box.eng->handle_rpc(
        "ivy", R"({"op":"bus.send","to":"wren","subject":"hello","body":"MAIL-STOPPED"})")).empty());
    box.settle();
    CHECK(box.count_from(0, "MAIL-STOPPED") == 1);
    CHECK(submit_window_prompt(*box.eng, box.seq, a, "/stop"));
    box.settle();
    if (!box.restart_server()) { CHECK(false); return; }
    box.settle();
    CHECK(box.count_from(0, "MAIL-STOPPED") == 1 && !box.eng->drivers().session(a)->driver_alive);
    const auto from = box.host.writes().size();
    CHECK(submit_window_prompt(*box.eng, box.seq, a, "go on"));
    for (int i = 0; i < 4; ++i) {
        box.settle();
        if (const auto t = box.eng->drivers().session(a)->open_turn; t != 0) box.done(t);
    }
    box.settle();
    CHECK(box.count_from(from, "MAIL-STOPPED") == 1 && box.count_from(from, "go on") == 1);
    CHECK(saw_marked_replay(box, from, "MAIL-STOPPED"));
}

// What the person sent was with the server that went, caught as it was handed over. A /stop, twice caught too, stops the AI
// before the mail of its cut turn is given again; a /compact caught twice is not tried a third time: it may be what ends the
// server; a prompt goes behind that mail (v1 Hub::putBack).
void test_what_was_caught_and_the_cut_mail() {
    for (const char* typed : {"/stop", "/compact", "PERSON-CAUGHT"}) {
        const bool stop = std::string(typed) == "/stop", prompt = typed[0] != '/';
        Box box("caughtstop", false);
        if (!box.open_engine()) { CHECK(false); return; }
        CHECK(box.add_ai("wren"));
        CHECK(box.add_ai("ivy"));
        const std::string a = box.open_session("wren", "main", (box.dir / "wren").string());
        CHECK(!box.open_session("ivy", "main", (box.dir / "ivy").string()).empty());
        CHECK(!mid_of(box.eng->handle_rpc(
            "ivy", R"({"op":"bus.send","to":"wren","subject":"hello","body":"MAIL-CUT"})")).empty());
        box.settle();
        CHECK(box.count_from(0, "MAIL-CUT") == 1 && box.eng->drivers().session(a)->open_turn != 0);
        auto& records = box.eng->store();
        sync::SyncCommand command;
        command.client_id = "fixture";
        command.client_epoch = 1;
        command.cmd_seq = 1;
        command.name = sync::kCmdSessionSubmitPrompt;
        std::string id;
        CHECK(records.transact([&](store::Transaction& tx) {
            return sync::enqueue_prompt_in_tx(tx, command, {a, typed}, id);
        }).is_ok());
        std::optional<sync::PromptOutboxRecord> caught;
        CHECK(sync::claim_next_queued_prompt(records, caught).is_ok() && caught && caught->request_id == id);
        if (!prompt) {
            CHECK(sync::recover_prompt_outbox(records, {}, nullptr, [](const auto&) { return sync::PromptFate::Again; }).is_ok());
            CHECK(sync::claim_next_queued_prompt(records, caught).is_ok() && caught && caught->request_id == id);
        }
        if (!box.restart_server()) { CHECK(false); return; }
        const auto from = box.host.writes().size();
        box.settle();
        CHECK(box.count_from(from, "MAIL-CUT") == (stop ? 0 : 1));
        if (prompt) {
            for (int i = 0; i < 3 && box.count_from(from, typed) == 0; ++i) {
                CHECK(box.count_from(from, "MAIL-CUT") == 1);
                box.done(box.eng->drivers().session(a)->open_turn);
                box.settle();
            }
            const auto first = [&](const char* text) {
                const auto& writes = box.host.writes();
                std::size_t at = from;
                while (at < writes.size() && writes[at].find(text) == std::string::npos) ++at;
                return at;
            };
            CHECK(box.count_from(from, typed) == 1 && first("MAIL-CUT") < first(typed));
        }
        CHECK(box.eng->drivers().session(a)->stopped_by_person == stop);
        CHECK(box.eng->store().list(sync::kKindPromptOutbox, "p/").empty());
        const auto record = box.eng->store().get(sync::kKindSessionStatus, a);
        sync::SessionStatusRecord status;
        CHECK(record && sync::decode_session_status_record(record->value, status) && status.uncertain_dispatch == (!stop && !prompt));
    }
}

// A person's prompt that lifts a stop keeps its head start while ACP is still loading.
void test_resume_prompt_precedes_cut_mail_while_antigravity_loads() {
    constexpr auto mail = "MAIL-BEFORE-ANTIGRAVITY-STOP";
    constexpr auto person = "PERSON-RESUMES-ANTIGRAVITY";
    Box box("cut-stopped-acp", false);
    box.host.speak_antigravity();
    if (!box.open_engine() || !box.add_ai("wren") || !box.add_ai("ivy")) { CHECK(false); return; }
    const auto sid = box.open_session("wren", "main", (box.dir / "wren").string(), dr::Harness::Antigravity);
    if (sid.empty() || box.open_session("ivy", "main", (box.dir / "ivy").string()).empty()) {
        CHECK(false);
        return;
    }
    CHECK(box.eng->bus().set_duty("wren", bus::Duty::On).ok);
    box.settle();
    const auto id = mid_of(box.eng->handle_rpc(
        "ivy", std::string(R"({"op":"bus.send","to":"wren","subject":"stop","body":")") + mail + R"("})"));
    CHECK(!id.empty());
    box.settle();
    CHECK(box.count_from(0, mail) == 1);
    CHECK(box.eng->drivers().session(sid)->open_turn != 0);
    CHECK(submit_window_prompt(*box.eng, box.seq, sid, "/stop"));
    box.settle();
    CHECK(box.eng->bus().stopped("wren"));
    CHECK(box.eng->drivers().session(sid)->stopped_by_person);
    CHECK(box.eng->drivers().session(sid)->open_turn != 0);  // the cancelled request has not answered

    box.host.hold_antigravity_load();
    box.host.finish_antigravity_prompts();
    if (!box.restart_server()) { CHECK(false); return; }
    const auto replay = box.host.writes().size();
    box.settle();
    CHECK(box.eng->bus().stopped("wren"));
    CHECK(box.eng->drivers().session(sid)->stopped_by_person);
    CHECK(box.count_from(replay, mail) == 0);

    CHECK(submit_window_prompt(*box.eng, box.seq, sid, person));
    CHECK(!box.eng->bus().stopped("wren"));
    box.settle();
    CHECK(box.eng->bus().dispatch_cut_replays() == 1);
    CHECK(box.count_from(replay, "\"method\":\"session/load\"") == 1);
    CHECK(box.eng->drivers().driver_not_ready(sid));
    CHECK(box.count_from(replay, mail) == 0 && box.count_from(replay, person) == 0);
    const auto record = box.eng->store().get(dr::DriverSessionManager::kSessionKind, sid);
    if (!record) { CHECK(false); return; }
    dr::SessionRecords records(box.eng->store());
    dr::SessionSnapshot saved;
    bool move_over = false;
    if (!records.load(*record, saved, move_over).is_ok()) { CHECK(false); return; }
    CHECK(saved.open_turn == 0 && saved.queue.size() == 2);
    if (saved.queue.size() == 2) {
        CHECK(saved.queue.front().text == person && saved.queue.front().resumes_stopped_session);
        CHECK(saved.queue.back().text.find(mail) != std::string::npos && saved.queue.back().replay_order != 0);
    }

    if (!box.host.answer_antigravity_load()) { CHECK(false); return; }
    for (int i = 0; i < 12; ++i) {
        box.clock.advance(1'000);
        box.settle();
    }
    CHECK(box.count_from(replay, person) == 1 && box.count_from(replay, mail) == 1);
    CHECK(saw_marked_replay(box, replay, mail));
    const auto& writes = box.host.writes();
    const auto first = writes.begin() + static_cast<std::ptrdiff_t>(replay);
    const auto person_write = std::find_if(first, writes.end(), [&](const std::string& line) {
        return line.find(person) != std::string::npos;
    });
    const auto replay_write = std::find_if(first, writes.end(), [&](const std::string& line) {
        return line.find(mail) != std::string::npos;
    });
    CHECK(replay_write != writes.end() && person_write < replay_write);
    CHECK(box.eng->bus().delivery_status("ivy", id).find("DELIVERED") != std::string::npos);
}

// v1 hub.cpp:586-596, 6030-6040: "/stop all" is the blank slate of every session of the AI: both tabs stopped, their
// queued prompts gone, another AI untouched.
void test_stop_all_stops_every_tab() {
    Box box("stopall", false);
    if (!box.open_engine()) { CHECK(false); return; }
    CHECK(box.add_ai("wren"));
    CHECK(box.add_ai("ivy"));
    const std::string a = box.open_session("wren", "main", (box.dir / "wren-a").string());
    const std::string b = box.open_session("wren", "side", (box.dir / "wren-2").string());
    const std::string c = box.open_session("ivy", "main", (box.dir / "ivy").string());
    CHECK(!a.empty() && !b.empty() && !c.empty());
    for (const auto& sid : {a, b, c}) {
        CHECK(box.eng->drivers().submit_prompt(sid, "open", nullptr, false, box.clock.now_ms()).is_ok());
        CHECK(box.eng->drivers().submit_prompt(sid, "QUEUED-PROMPT", nullptr, false, box.clock.now_ms()).is_ok());
    }
    CHECK(submit_window_prompt(*box.eng, box.seq, a, "/stop all"));
    box.settle();
    CHECK(box.eng->bus().stopped("wren") && !box.eng->bus().stopped("ivy"));
    for (const auto& sid : {a, b}) {
        const auto* s = box.eng->drivers().session(sid);
        CHECK(s && s->stopped_by_person && s->queue.empty() && s->open_turn != 0);
    }
    const auto* other = box.eng->drivers().session(c);
    CHECK(other && !other->stopped_by_person && other->queue.size() == 1);
    CHECK(box.count_from(0, "QUEUED-PROMPT") == 0);
    // Each tab's driver ends once its stopped turn has, and none starts again by itself; the other AI goes on.
    box.done(box.eng->drivers().session(a)->open_turn);
    box.settle();
    for (int i = 0; i < 20; ++i) {
        box.clock.advance(10'000);
        box.settle();
    }
    for (const auto& sid : {a, b}) {
        const auto* s = box.eng->drivers().session(sid);
        CHECK(s && s->stopped_by_person && !s->driver_alive && !s->driver_down && s->open_turn == 0);
    }
    CHECK(box.host.inner().spawned_specs().size() == 3);
    CHECK(box.eng->drivers().session(c)->driver_alive && box.count_from(0, "QUEUED-PROMPT") == 1);
}

std::string mid_of(const std::string& sent) {
    const auto key = sent.find("message_id");
    const auto q1 = key == std::string::npos ? key : sent.find('"', key + 12);
    const auto q2 = q1 == std::string::npos ? q1 : sent.find('"', q1 + 1);
    if (q1 == std::string::npos || q2 == std::string::npos) return {};
    return sent.substr(q1 + 1, q2 - q1 - 1);
}

std::optional<std::uint64_t> json_id(const std::string& line) {
    const auto marker = std::string("\"id\":");
    const auto at = line.find(marker);
    if (at == std::string::npos) return std::nullopt;
    const char* begin = line.data() + at + marker.size();
    while (*begin == ' ') ++begin;
    std::uint64_t value = 0;
    const auto parsed = std::from_chars(begin, line.data() + line.size(), value);
    if (parsed.ec != std::errc{}) return std::nullopt;
    return value;
}

void test_codex_boot_queue_is_accepted_once() {
    Box box("codex", false);
    if (!box.open_engine()) { CHECK(false); return; }
    CHECK(box.add_ai("wren"));
    CHECK(box.add_ai("ivy"));
    const std::string a = box.open_codex("wren", (box.dir / "wren").string());
    CHECK(!a.empty());
    CHECK(!box.open_session("ivy", "main", (box.dir / "ivy").string()).empty());
    const std::string sent = box.eng->handle_rpc(
        "ivy", R"({"op":"bus.send","to":"wren","subject":"hello","body":"BOOT-QUEUE-BODY"})");
    CHECK(sent.find("message_id") != std::string::npos);
    for (int i = 0; i < 4; ++i) box.settle();
    // The message waits in the bus, its receipt true, while the driver boots.
    CHECK(box.eng->drivers().session(a)->queue.empty());
    CHECK(box.eng->drivers().session(a)->open_turn == 0);
    CHECK(box.eng->handle_rpc("ivy", std::string(R"({"op":"bus.status","message_id":")") + mid_of(sent) + R"("})")
              .find("DELIVERED") == std::string::npos);
    int body_starts = 0;
    for (const auto& w : box.host.writes()) {
        if (w.find("turn/start") != std::string::npos && w.find("BOOT-QUEUE-BODY") != std::string::npos)
            ++body_starts;
    }
    CHECK(body_starts == 0);
    std::optional<std::uint64_t> init_id;
    for (const auto& w : box.host.writes()) {
        if (w.find("initialize") == std::string::npos) continue;
        init_id = json_id(w);
    }
    CHECK(init_id.has_value());
    box.host.inner().enqueue_stdout_all(R"({"id":999,"result":{"userAgent":"wrong"}})");
    box.settle();
    CHECK(box.eng->drivers().session(a)->open_turn == 0);
    box.host.inner().enqueue_stdout_all("{\"id\":" + std::to_string(*init_id) +
        R"(,"result":{"userAgent":"fixture"}})");
    box.settle();
    // Codex's account is read before its thread opens (sign_in.cpp codex_account_answered).
    std::optional<std::uint64_t> account_id;
    for (const auto& w : box.host.writes()) {
        if (w.find("account/read") != std::string::npos) account_id = json_id(w);
    }
    CHECK(account_id.has_value());
    box.host.inner().enqueue_stdout_all("{\"id\":" + std::to_string(account_id.value_or(0)) +
        R"(,"result":{"account":{"type":"chatgpt","planType":"plus"}}})");
    box.settle();
    std::optional<std::uint64_t> start_id;
    for (const auto& w : box.host.writes()) {
        if (w.find("thread/start") == std::string::npos) continue;
        start_id = json_id(w);
    }
    CHECK(start_id.has_value());
    box.host.inner().enqueue_stdout_all("{\"id\":" + std::to_string(*start_id) +
        R"(,"result":{"thread":{"id":"th-42"}}})");
    box.settle();
    body_starts = 0;
    for (const auto& w : box.host.writes()) {
        if (w.find("turn/start") != std::string::npos && w.find("BOOT-QUEUE-BODY") != std::string::npos)
            ++body_starts;
    }
    CHECK(body_starts == 1);
    CHECK(box.eng->drivers().session(a)->queue.empty());
}

// A wake an AI set for itself that fires while its driver boots goes with the person's /stop: it is still the bus's.
// A friend's mail opens a Codex turn whose nexus tools failed: it goes back to the queue and a fresh driver has it. A server
// that ends in that turn leaves it no less owed than any other mail of a cut turn: given again once, saying so.
void test_mail_put_back_after_the_tools_failed_survives_a_cut() {
    constexpr auto mail = "MAIL-PUT-BACK";
    Box box("codex-tools", false);
    if (!box.open_engine() || !box.add_ai("wren") || !box.add_ai("ivy")) { CHECK(false); return; }
    const std::string a = box.open_codex("wren", (box.dir / "wren").string());
    if (a.empty() || box.open_session("ivy", "main", (box.dir / "ivy").string()).empty()) { CHECK(false); return; }
    std::size_t read = 0;
    const auto boot = [&] {     // answers each request of a starting Codex as it comes
        for (int i = 0; i < 6; ++i) {
            box.settle();
            const auto writes = box.host.writes();
            for (; read < writes.size(); ++read) {
                const auto& w = writes[read];
                const auto id = json_id(w);
                const auto has = [&](const char* what) { return w.find(what) != std::string::npos; };
                const char* result = has("\"initialize\"") ? R"({"userAgent":"fixture"})"
                    : has("\"account/read\"") ? R"({"account":{"type":"chatgpt","planType":"plus"}})"
                    : has("\"thread/start\"") || has("\"thread/resume\"") ? R"({"thread":{"id":"th-42"}})" : nullptr;
                if (id && result) box.host.inner().enqueue_stdout_all("{\"id\":" + std::to_string(*id) + ",\"result\":" + result + "}");
            }
        }
    };
    const auto turns = [&](std::size_t from) {
        const auto writes = box.host.writes();
        return std::count_if(writes.begin() + static_cast<std::ptrdiff_t>(from), writes.end(), [&](const auto& w) {
            return w.find("turn/start") != std::string::npos && w.find(mail) != std::string::npos;
        });
    };
    const auto rows = [&] {
        const auto& all = box.eng->drivers().session(a)->transcript;
        return std::count_if(all.begin(), all.end(), [&](const auto& row) { return row.text.find(mail) != std::string::npos; });
    };
    boot();
    const auto id = mid_of(box.eng->handle_rpc(
        "ivy", std::string(R"({"op":"bus.send","to":"wren","subject":"work","body":")") + mail + R"("})"));
    boot();
    const auto attempt = box.eng->drivers().session(a)->opening_give;
    CHECK(!id.empty() && turns(0) == 1 && attempt != 0 && rows() == 1);
    box.host.inner().enqueue_stdout_all(
        R"({"method":"mcpServer/startupStatus/updated","params":{"threadId":"th-42","name":"nexus","status":"failed","error":"gone"}})");
    box.settle();
    const auto* put_back = box.eng->drivers().session(a);
    CHECK(put_back->open_turn == 0 && put_back->queue.size() == 1);
    CHECK(!put_back->queue.empty() && put_back->queue.front().give == attempt);
    CHECK(box.eng->drivers().has_queued_bus_attempt(attempt));
    box.clock.advance(6'000);
    boot();
    const auto* again = box.eng->drivers().session(a);
    CHECK(turns(0) == 2 && again->open_turn != 0 && again->opening_give == attempt);
    CHECK(again->turn_gives == std::vector<std::uint64_t>{attempt} && rows() == 1);

    const auto from = box.host.writes().size();
    if (!box.restart_server()) { CHECK(false); return; }
    CHECK(box.eng->bus().delivery_status("ivy", id).find("DELIVERED") == std::string::npos);
    boot();
    CHECK(turns(from) == 1 && saw_marked_replay(box, from, mail) && rows() == 1);
    CHECK(box.count_from(from, "The session was interrupted. Please continue") == 0);
    CHECK(box.eng->bus().delivery_status("ivy", id).find("DELIVERED") != std::string::npos);
}

void test_own_wake_during_a_boot_goes_with_the_stop() {
    Box box("ownwake", false);
    if (!box.open_engine()) { CHECK(false); return; }
    CHECK(box.add_ai("wren"));
    CHECK(box.add_ai("ivy"));
    const std::string a = box.open_codex("wren", (box.dir / "wren").string());
    CHECK(!a.empty());
    CHECK(!box.open_session("ivy", "main", (box.dir / "ivy").string()).empty());
    const std::string own = box.eng->handle_rpc(
        "wren", R"({"op":"bus.send","to":"wren","subject":"note","body":"OWN-WAKE-BODY"})");
    CHECK(own.find("message_id") != std::string::npos);
    const std::string mail = box.eng->handle_rpc(
        "ivy", R"({"op":"bus.send","to":"wren","subject":"hello","body":"IVY-MAIL-BODY"})");
    CHECK(mail.find("message_id") != std::string::npos);
    box.settle();
    CHECK(box.eng->drivers().session(a)->queue.empty());
    CHECK(submit_window_prompt(*box.eng, box.seq, a, "/stop"));
    box.settle();
    CHECK(box.eng->bus().stopped("wren"));
    CHECK(box.eng->handle_rpc("ivy", std::string(R"({"op":"bus.status","message_id":")") + mid_of(mail) + R"("})")
              .find("STOPPED") != std::string::npos);
    CHECK(box.count_from(0, "IVY-MAIL-BODY") == 0);
    CHECK(box.eng->handle_rpc("wren", std::string(R"({"op":"bus.status","message_id":")") + mid_of(own) + R"("})")
              .find("blank slate") != std::string::npos);
}
// What nexus_bus_status start and restart answer an AI, as its harness reads it.
std::string mend(Box& box, const std::string& by, bool admin, const char* action, const std::string& name) {
    static int id = 0;
    const broker::CallerContext caller{by, "made-up-owner", "robotgamedevelopers", admin, "0", false, {}, {}, ""};
    return box.eng->broker().handle_json(
        caller, R"({"jsonrpc":"2.0","id":)" + std::to_string(++id) +
                    R"(,"method":"tools/call","params":{"name":"nexus_bus_status","arguments":)" +
                    R"({"action":")" + action + R"(","name":")" + name + R"("}}})");
}
bool says(const std::string& text, const char* words) {
    if (text.find(words) != std::string::npos) return true;
    std::fprintf(stderr, "not said: %s\nin: %s\n", words, text.c_str());
    return false;
}

// An AI with fleet admin restarts another whose turn does not answer (v1.0.80 tests/server/notes_test.cpp
// stalledTurnShownAndRestarted): the person's stop, then its stop ended, so that the mail that waits goes to a fresh driver,
// which reads first who restarted it. (What its harness never took in: app/drivers/tests/restart_test.cpp.)
void test_an_admin_restarts_a_friend() {
    Box box("mend", false);
    if (!box.open_engine()) { CHECK(false); return; }
    CHECK(box.add_ai("wren") && box.add_ai("ivy"));
    const std::string a = box.open_session("wren", "main", (box.dir / "wren").string());
    CHECK(!box.open_session("ivy", "main", (box.dir / "ivy").string()).empty());
    if (a.empty()) { CHECK(false); return; }
    auto& drivers = box.eng->drivers();
    CHECK(drivers.submit_prompt(a, "long work", nullptr, false, box.clock.now_ms()).is_ok());
    box.settle();
    const auto turn = drivers.session(a)->open_turn;
    CHECK(turn != 0);
    CHECK(drivers.submit_prompt(a, "MAIL-THAT-WAITS", nullptr, true, box.clock.now_ms()).is_ok());
    CHECK(drivers.submit_prompt(a, "PERSONS-QUEUED", nullptr, false, box.clock.now_ms()).is_ok());
    std::string own, why;
    CHECK(box.eng->broker().ledger().declare("wren", "a job elsewhere", "", "", own, why));
    CHECK(says(mend(box, "ivy", false, "restart", "wren"), "Only an AI with fleet admin"));
    CHECK(says(mend(box, "ivy", true, "restart", "ivy"), "You cannot restart yourself"));
    CHECK(says(mend(box, "ivy", true, "restart", "zed"), "No AI named zed"));
    box.settle();
    CHECK(drivers.session(a)->open_turn == turn);
    const auto from = box.host.writes().size();
    const auto old = drivers.driver_pid(a);
    const std::string answer = mend(box, "ivy", true, "restart", "wren");
    CHECK(says(answer, "Restarting wren as the person's stop does"));
    CHECK(says(answer, ("turn " + std::to_string(turn) + " stopped").c_str()));
    CHECK(says(answer, "1 queued prompt(s) of the person's dropped; 1 message(s) from other AIs kept for its fresh driver"));
    CHECK(says(answer, "Its stop ends with the restart"));
    CHECK(says(mend(box, "ivy", true, "restart", "wren"), "already asked for"));
    CHECK(drivers.driver_pid(a) == old);  // the next pass does it, never the call
    for (int i = 0; i < 4; ++i) {
        box.settle();
        box.clock.advance(3000);
    }
    CHECK(!box.eng->bus().stopped("wren") && !box.eng->bus().awaiting_person("wren"));
    const auto* now = drivers.session(a);
    CHECK(now->driver_alive && !now->stopped_by_person && !now->await_person && now->open_turn != 0);
    CHECK(drivers.driver_pid(a) != old);
    CHECK(box.count_from(from, "ivy restarted you (nexus_bus_status restart) at ") == 1);
    CHECK(box.count_from(from, "MAIL-THAT-WAITS") == 1);
    CHECK(box.count_from(from, "PERSONS-QUEUED") == 0);
    CHECK(box.eng->broker().ledger().list("wren").empty());
}

// The person had stopped it: the restart ends its driver all the same, and only the person's prompt starts another.
// The message that the restart gives again keeps its receipt: when the server is cut in the fresh driver's turn, the bus
// gives it once more, as it does any mail of a cut turn.
void test_a_message_given_again_by_a_restart_survives_a_cut() {
    constexpr auto body = "MAIL-NOT-TAKEN-IN";
    store::MemFs mem;
    Box box("mend-cut", false, &mem);
    box.host.speak_antigravity();
    if (!box.open_engine() || !box.add_ai("wren") || !box.add_ai("ivy")) { CHECK(false); return; }
    const std::string a = box.open_session("wren", "main", (box.dir / "wren").string(), dr::Harness::Antigravity);
    if (a.empty() || box.open_session("ivy", "main", (box.dir / "ivy").string()).empty()) { CHECK(false); return; }
    box.settle();
    CHECK(submit_window_prompt(*box.eng, box.seq, a, "long work"));
    box.settle();
    box.host.inner().enqueue_stdout_all(
        R"({"method":"session/update","params":{"sessionId":"cut-mail-fixture","update":{"sessionUpdate":"agent_message_chunk","content":{"type":"text","text":"working"}}}})");
    box.settle();
    box.clock.advance(1'000);
    box.settle();
    const auto id = mid_of(box.eng->handle_rpc(
        "ivy", std::string(R"({"op":"bus.send","to":"wren","subject":"hello","body":")") + body + R"("})"));
    box.settle();
    CHECK(!id.empty() && box.count_from(0, body) == 1);
    CHECK(box.eng->drivers().session(a)->peer_steers_sent.size() == 1 && box.eng->drivers().session(a)->peer_steers_sent.front().give != 0);
    const auto settle = [&] {
        for (int i = 0; i < 6; ++i) {
            box.settle();
            box.clock.advance(3000);
        }
    };
    auto from = box.host.writes().size();
    CHECK(says(mend(box, "ivy", true, "restart", "wren"), "Restarting wren"));
    settle();
    CHECK(box.count_from(from, body) == 1 && box.eng->drivers().session(a)->open_turn != 0);
    CHECK(box.eng->drivers().session(a)->turn_gives.size() == 1);
    CHECK(box.eng->bus().delivery_status("ivy", id).find("DELIVERED") != std::string::npos);
    from = box.host.writes().size();
    mem.kill();
    box.eng.reset();
    mem.clean_reboot();
    box.eng = std::make_unique<engine::UnifiedServerEngine>(box.cfg);
    if (!box.eng->open(/*is_restart_recovery=*/true, /*live_drivers=*/nullptr).ok()) { CHECK(false); return; }
    CHECK(box.eng->bus().delivery_status("ivy", id).find("nexus gives it again") != std::string::npos);
    settle();
    CHECK(box.count_from(from, body) == 1);
}

void test_an_admins_restart_keeps_the_persons_stop() {
    Box box("mend-stopped", false);
    if (!box.open_engine()) { CHECK(false); return; }
    CHECK(box.add_ai("wren") && box.add_ai("ivy"));
    const std::string a = box.open_session("wren", "main", (box.dir / "wren").string());
    if (a.empty()) { CHECK(false); return; }
    CHECK(box.eng->drivers().submit_prompt(a, "long work", nullptr, false, box.clock.now_ms()).is_ok());
    CHECK(submit_window_prompt(*box.eng, box.seq, a, "/stop"));
    box.settle();
    const auto from = box.host.writes().size();
    CHECK(says(mend(box, "ivy", true, "restart", "wren"), "The person had stopped wren, so it stays stopped"));
    CHECK(!mid_of(box.eng->handle_rpc("ivy", R"({"op":"bus.send","to":"wren","subject":"q","body":"MAIL-HELD"})")).empty());
    box.settle();
    CHECK(box.eng->bus().stopped("wren") && box.eng->drivers().session(a)->stopped_by_person);
    CHECK(!box.eng->drivers().session(a)->driver_alive && box.count_from(from, "MAIL-HELD") == 0);
    CHECK(submit_window_prompt(*box.eng, box.seq, a, "go on now"));
    for (int i = 0; i < 4; ++i) {
        box.settle();
        box.clock.advance(3000);
    }
    CHECK(box.count_from(from, "go on now") == 1 && box.count_from(from, "ivy restarted you") == 1);
}

// A start mends a driver nexus stopped starting (v1 notes_test.cpp adminStartsAFriend); a hold for a sign-in is the
// person's, whichever is asked.
void test_an_admin_starts_a_friend() {
    Box box("mend-start", true);
    if (!box.open_engine()) { CHECK(false); return; }
    CHECK(box.add_ai("wren") && box.add_ai("ivy"));
    const std::string a = box.open_session("wren", "main", (box.dir / "wren-b").string());
    if (a.empty()) { CHECK(false); return; }
    auto& drivers = box.eng->drivers();
    CHECK(says(mend(box, "ivy", true, "start", "wren"), "wren is not down (idle): nothing to start"));
    CHECK(says(mend(box, "ivy", false, "start", "wren"), "Only an AI with fleet admin"));
    CHECK(drivers.handle_driver_crash(a, "killed").is_ok());
    (void)drivers.submit_prompt(a, "WAITS-FOR-A-DRIVER", nullptr, false, box.clock.now_ms());
    for (int i = 0; i < 12 && !drivers.session(a)->starts_held; ++i) {
        box.settle();
        box.clock.advance(60000);
    }
    CHECK(drivers.session(a)->starts_held);
    box.host.let_starts_work();
    const auto from = box.host.writes().size();
    box.settle();
    CHECK(box.count_from(from, "WAITS-FOR-A-DRIVER") == 0);  // nothing starts it by itself
    const std::string answer = mend(box, "ivy", true, "start", "wren");
    CHECK(says(answer, "wren was down (nexus stopped starting its driver after 3 failed starts"));
    CHECK(says(answer, "its driver starts now for what waits"));
    box.settle();
    CHECK(box.count_from(from, "WAITS-FOR-A-DRIVER") == 1);
    CHECK(box.count_from(from, "[nexus: ivy asked nexus to start your driver again. It was down: nexus stopped starting") == 1);
    CHECK(drivers.session(a)->driver_alive && !drivers.session(a)->starts_held);

    proto::Error refused;
    refused.cause = "Not signed in";
    refused.code = proto::ErrorCode::NoCredential;
    refused.turn = drivers.session(a)->open_turn;
    box.host.inner().enqueue_stdout_all(proto::encode_driver_message(refused));
    box.settle();
    CHECK(drivers.held_for_sign_in(a));
    const auto after = box.host.writes().size();
    CHECK(says(mend(box, "ivy", true, "start", "wren"), "needs a sign-in, which only the person can give"));
    box.settle();
    CHECK(drivers.held_for_sign_in(a));
    CHECK(says(mend(box, "ivy", true, "restart", "wren"), "Restarting wren"));
    CHECK(!mid_of(box.eng->handle_rpc("ivy", R"({"op":"bus.send","to":"wren","subject":"q","body":"MAIL-FOR-LATER"})")).empty());
    for (int i = 0; i < 4; ++i) {
        box.settle();
        box.clock.advance(3000);
    }
    CHECK(drivers.held_for_sign_in(a) && box.count_from(after, "MAIL-FOR-LATER") == 0);
}
}  // namespace

int main(int argc, char** argv) {
    const int asked = cases::run(argc, argv, {
        {"an_admin_restarts_a_friend", test_an_admin_restarts_a_friend},
        {"a_message_given_again_by_a_restart_survives_a_cut", test_a_message_given_again_by_a_restart_survives_a_cut},
        {"an_admins_restart_keeps_the_persons_stop", test_an_admins_restart_keeps_the_persons_stop},
        {"an_admin_starts_a_friend", test_an_admin_starts_a_friend},
        {"resolved_notice_cut_survives_cold_reopen", test_resolved_notice_cut_survives_cold_reopen},
        {"compaction_checkpoint_refusal_then_cold_reopen", test_compaction_checkpoint_refusal_then_cold_reopen},
        {"sealed_projection_survives_cold_reopen", test_sealed_projection_survives_cold_reopen},
        {"own_wake_during_a_boot_goes_with_the_stop", test_own_wake_during_a_boot_goes_with_the_stop},
        {"partial_start_keeps_the_bus_stopped", test_partial_start_keeps_the_bus_stopped},
        {"restart_delivers_held_mail_once", test_restart_delivers_held_mail_once},
        {"stop_all_stops_every_tab", test_stop_all_stops_every_tab},
        {"a_cut_turns_mail_is_given_again", test_a_cut_turns_mail_is_given_again},
        {"cut_mail_precedes_the_person_prompt_queued_behind_it", test_cut_mail_precedes_the_person_prompt_queued_behind_it},
        {"cut_mail_waits_in_the_queue_during_a_credit_hold_kept", [] { test_cut_mail_waits_in_the_queue_during_a_credit_hold(false); }},
        {"cut_mail_waits_in_the_queue_during_a_credit_hold_then_cleared", [] { test_cut_mail_waits_in_the_queue_during_a_credit_hold(true); }},
        {"cut_mail_distinguishes_a_held_steer", test_cut_mail_distinguishes_a_held_steer},
        {"muse_model_failure_keeps_accepted_mail", test_muse_model_failure_keeps_accepted_mail},
        {"unknown_notice_survives_a_cut_before_its_first_write", test_unknown_notice_survives_a_cut_before_its_first_write},
        {"muse_deferred_peer_write_recovers_only_when_unwritten", test_muse_deferred_peer_write_recovers_only_when_unwritten},
        {"idle_muse_exit_before_model_answer_keeps_the_peer_opener", test_idle_muse_exit_before_model_answer_keeps_the_peer_opener},
        {"mail_steered_behind_an_unwritten_person_prompt_survives_two_cuts", test_mail_steered_behind_an_unwritten_person_prompt_survives_two_cuts},
        {"a_cut_turns_wake_is_not_given_again_alone", [] { test_a_cut_turns_wake_is_not_given_again(false); }},
        {"a_cut_turns_wake_is_not_given_again_behind_a_person_prompt", [] { test_a_cut_turns_wake_is_not_given_again(true); }},
        {"muse_timer_waiting_for_model_person_stop", [] { test_muse_timer_waiting_for_model(MuseSelfTimerInterruption::PersonStop); }},
        {"muse_timer_waiting_for_model_driver_exit", [] { test_muse_timer_waiting_for_model(MuseSelfTimerInterruption::DriverExit); }},
        {"muse_timer_waiting_for_model_server_power_cuts", [] { test_muse_timer_waiting_for_model(MuseSelfTimerInterruption::ServerPowerCuts); }},
        {"unwritten_external_wake_survives_stop_while_waiting", [] { test_unwritten_external_wake_survives(MuseWakeInterruption::StopWhileWaiting); }},
        {"unwritten_external_wake_survives_exit_before_stop", [] { test_unwritten_external_wake_survives(MuseWakeInterruption::ExitBeforeStop); }},
        {"unwritten_external_wake_survives_server_power_cut", [] { test_unwritten_external_wake_survives(MuseWakeInterruption::ServerPowerCut); }},
        {"unwritten_external_wake_survives_mixed_immediate", [] { test_unwritten_external_wake_survives(MuseWakeInterruption::MixedImmediate); }},
        {"unwritten_external_wake_survives_mixed_parked", [] { test_unwritten_external_wake_survives(MuseWakeInterruption::MixedParked); }},
        {"reopening_after_stop_does_not_resume_the_cancelled_turn", test_reopening_after_stop_does_not_resume_the_cancelled_turn},
        {"a_stopped_ais_cut_mail_waits", test_a_stopped_ais_cut_mail_waits},
        {"what_was_caught_and_the_cut_mail", test_what_was_caught_and_the_cut_mail},
        {"resume_prompt_precedes_cut_mail_while_antigravity_loads", test_resume_prompt_precedes_cut_mail_while_antigravity_loads},
        {"codex_boot_queue_is_accepted_once", test_codex_boot_queue_is_accepted_once},
        {"mail_put_back_after_the_tools_failed_survives_a_cut", test_mail_put_back_after_the_tools_failed_survives_a_cut},
    });
    if (asked != 0) return asked;
    if (g_failed != 0) {
        std::fprintf(stderr, "app_engine_restart_stop: %d checks, %d failed\n", g_checks, g_failed);
        return 1;
    }
    std::printf("app_engine_restart_stop: %d checks passed\n", g_checks);
    return 0;
}

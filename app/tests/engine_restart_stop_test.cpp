// A person's /restart through the window slash path.
// A start that fails on one tab leaves every session of that AI stopped, and the bus stays stopped.
/* A start that works keeps held mail until the person prompts, then each message runs once. */
/* A message for a booting Codex waits in the bus, and is given once when the boot is over. */
#include "app/engine/engine.h"
#include "app/sync/prompt_outbox.h"
#include "app/sync/transcript_log.h"
#include "app/drivers/protocol.h"

#include <cstdio>
#include <charconv>
#include <optional>
#include <filesystem>
#include <memory>
#include <string>
#include <unistd.h>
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
        inner_.set_reply_handler([this](std::string_view line) {
            writes_.emplace_back(line);
            return std::vector<std::string>{};
        });
    }
    dr::Status spawn(const dr::HarnessLaunchSpec& spec, const std::vector<int>& preserve_fds,
                     std::unique_ptr<dr::ProcessHandle>& out) override {
        if (fail_second_b_ && spec.cwd.find("wren-b") != std::string::npos) {
            if (++b_spawns_ >= 2) return dr::Status::failed("wren-b refused");
        }
        return inner_.spawn(spec, preserve_fds, out);
    }
    const std::vector<std::string>& writes() const { return writes_; }
    dr::MockProcessHost& inner() { return inner_; }

private:
    dr::MockProcessHost inner_;
    std::vector<std::string> writes_;
    bool fail_second_b_ = false;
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
    bool open_engine() { return eng && !dir.empty() && eng->open().ok(); }
    bool add_ai(const std::string& name) {
        vault::PqIdentity id;
        if (!eng->vault().create_seat_identity(name, name, vault::Owner{"made-up-owner"}, id, true, false).ok()) return false;
        return eng->bus().add_ai(name).ok;
    }
    std::string open_session(const std::string& ai, const std::string& slug, const std::string& project) {
        std::uint64_t sid = 0;
        if (!eng->bus().open_session(ai, sid, slug, "local", true).ok) return {};
        dr::SessionConfig c;
        c.session_id = std::to_string(sid);
        c.ai_name = ai;
        c.harness = dr::Harness::Mock;
        c.binary = "/bin/mock";
        c.project_dir = project;
        std::error_code ec;
        std::filesystem::create_directories(c.project_dir, ec);
        if (!eng->drivers().create_or_update_session(c).is_ok()) return {};
        if (!eng->drivers().start_driver(c.session_id).is_ok()) return {};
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
        CHECK(s && s->stopped_by_person && s->queue.empty());
    }
    const auto* other = box.eng->drivers().session(c);
    CHECK(other && !other->stopped_by_person && other->queue.size() == 1);
    CHECK(box.count_from(0, "QUEUED-PROMPT") == 0);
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
}  // namespace

int main() {
    test_resolved_notice_cut_survives_cold_reopen();
    test_compaction_checkpoint_refusal_then_cold_reopen();
    test_sealed_projection_survives_cold_reopen();
    test_own_wake_during_a_boot_goes_with_the_stop();
    test_partial_start_keeps_the_bus_stopped();
    test_restart_delivers_held_mail_once();
    test_stop_all_stops_every_tab();
    test_codex_boot_queue_is_accepted_once();
    if (g_failed != 0) {
        std::fprintf(stderr, "app_engine_restart_stop: %d checks, %d failed\n", g_checks, g_failed);
        return 1;
    }
    std::printf("app_engine_restart_stop: %d checks passed\n", g_checks);
    return 0;
}

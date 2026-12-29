// Row 3.8 (after-commit), drivers: unit checks beside the parity suite
// (tests/behaviour/v1-parity/after-commit/after_commit_drivers_test.cpp), for paths it does not reach:
//   1. a person's steer that preempts a blocked MCP wait, whose yield line fails to write: memory and the store keep
//      the wait, nothing is pending, no steer line is written;
//   2. an account release whose one commit the store refuses (not fails): every session on the account stays held,
//      as stored, nobody is woken and the reply goes on; the next release commits and wakes;
//   3. TurnEndUndo: a Done whose commit fails leaves the session as it was before the Done, field for field;
//   4. a legacy process failure has no write evidence, even when it uses the native EPIPE diagnostic.
// MemFs store, scripted and mock process hosts, made-up names; no real time, sockets or processes. The one thing on
// disk is the account home an Antigravity start writes its room in (row 1.16), in this test's own working directory.

#include "json.h"
#include "sessions.h"

#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <memory>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace {

using namespace nexus::app::drivers;
namespace st = nexus::app::store;

int g_failures = 0;

void check(bool ok, const char* what, int line) {
    if (ok) return;
    ++g_failures;
    std::fprintf(stderr, "after_commit_test: CHECK FAILED at line %d: %s\n", line, what);
}
#define CHECK(expr) check((expr), #expr, __LINE__)

Status pass_through_wall(const SessionConfig&, const HarnessLaunchOptions&, std::vector<std::string>& argv,
                         std::vector<int>&) {
    argv.insert(argv.begin(), {"/test/wall-exec", "--"});
    return Status::ok();
}

// A driver whose writes fail while *fail is set; the lines it took are kept.
constexpr auto kBrokenPipeMessage = "write to driver stdin failed: EPIPE (driver exited)";

class ScriptedHandle : public ProcessHandle {
public:
    explicit ScriptedHandle(const bool* fail) : fail_(fail) {}
    Status write_line(std::string_view line) override {
        if (*fail_) return Status::failed(kBrokenPipeMessage);
        written.emplace_back(line);
        return Status::ok();
    }
    Status close_stdin() override { return Status::ok(); }
    Status read_lines(int, std::vector<std::string>& lines_out, bool& eof_out) override {
        lines_out = std::exchange(to_read, {});
        eof_out = false;
        return Status::ok();
    }
    ProcessExit poll_exit() override { return {}; }
    Status terminate(bool) override { return Status::ok(); }
    std::int64_t pid() const override { return 4848; }
    std::vector<std::string> written;
    std::vector<std::string> to_read;

private:
    const bool* fail_;
};

class ExplicitlyUnwrittenHandle final : public ScriptedHandle {
public:
    using ScriptedHandle::ScriptedHandle;

    ProcessWriteResult write_line_with_evidence(std::string_view line) override {
        Status status = write_line(line);
        const bool rejected_without_writing = !status.is_ok();  // scripted failure happens before accepting a line
        return {std::move(status), rejected_without_writing};
    }
};

void legacy_write_failure_carries_no_evidence() {
    const bool fail = true;
    ScriptedHandle legacy(&fail);
    ExplicitlyUnwrittenHandle explicit_proof(&fail);
    const auto rejected = legacy.write_line_with_evidence("fixture frame");
    ProcessHandle& with_evidence = explicit_proof;
    const auto proven = with_evidence.write_line_with_evidence("fixture frame");

    CHECK(rejected.status.code() == Status::Code::Failed && rejected.status.message() == kBrokenPipeMessage);
    CHECK(proven.status.code() == rejected.status.code() && proven.status.message() == rejected.status.message());
    CHECK(!rejected.definitely_unwritten);
    CHECK(proven.definitely_unwritten);
    CHECK(legacy.written.empty() && explicit_proof.written.empty());
}

class ScriptedHost final : public ProcessHost {
public:
    bool fail_writes = false;
    ScriptedHandle* last = nullptr;
    Status spawn(const HarnessLaunchSpec&, const std::vector<int>&, std::unique_ptr<ProcessHandle>& out) override {
        auto h = std::make_unique<ScriptedHandle>(&fail_writes);
        last = h.get();
        out = std::move(h);
        return Status::ok();
    }
};

// The library as shipped starts a Mock driver only for the admin seat (sessions.cpp start_driver): every made-up AI
// here is admin, which changes only that start decision, not the turn, steer, credits or commit paths checked here.
void admin_only(DriverSessionManager& mgr) {
    mgr.set_admin_authority([](const std::string&) { return true; });
}

// Made anew by main; a start writes its harness's room here, and is refused where it cannot.
std::filesystem::path account_home() { return std::filesystem::current_path() / "after-commit-account-home"; }

SessionConfig made_up_config(const std::string& id, Harness harness, const std::string& account) {
    SessionConfig cfg;
    cfg.session_id = id;
    cfg.ai_name = id;
    cfg.harness = harness;
    cfg.account = account;
    cfg.binary = "/bin/made-up-cli";
    cfg.account_home = account_home().string();
    cfg.project_dir = "/nx-after-commit/project";
    return cfg;
}

// The stored record of a session, as JSON (kSessionKind).
bool stored_record(const st::Store& store, const std::string& id, JsonValue& doc) {
    const auto rec = store.get(DriverSessionManager::kSessionKind, id);
    if (!rec) return false;
    return parse_json(std::string(rec->value.begin(), rec->value.end()), doc).is_ok();
}

void preempt_yield_write_fails() {
    st::MemFs mem;
    std::unique_ptr<st::Store> store;
    CHECK(st::Store::open(mem, "ac-preempt", st::OpenOptions{}, store).is_ok());
    ScriptedHost host;
    std::unique_ptr<DriverSessionManager> mgr;
    CHECK(DriverSessionManager::open(*store, host, "srv-ac", "/nx-after-commit", mgr).is_ok());
    mgr->set_wall_wrapper(pass_through_wall);
    admin_only(*mgr);
    CHECK(mgr->create_or_update_session(made_up_config("agy", Harness::Antigravity, "")).is_ok());
    // Antigravity opens its session (request 2, after initialize) before its first prompt (row 2.3).
    CHECK(mgr->start_driver("agy").is_ok() && host.last != nullptr);
    if (host.last == nullptr) return;
    host.last->to_read = {R"({"jsonrpc":"2.0","id":2,"result":{"sessionId":"made-up-session"}})"};
    CHECK(mgr->poll_session("agy", 0, 1).is_ok());
    std::uint64_t turn = 0;
    CHECK(mgr->submit_prompt("agy", "made-up first prompt", &turn, false, 1).is_ok() && turn != 0);
    CHECK(mgr->begin_mcp_wait("agy", "made-up-nonce", "nexus_bus_status").is_ok());
    CHECK(host.last != nullptr);
    const std::size_t lines_before = host.last ? host.last->written.size() : 0;

    host.fail_writes = true;
    std::string notice;
    const Status st = mgr->steer_open_turn("agy", "made-up person steer", /*person=*/true, &notice, 2);
    CHECK(!st.is_ok());
    CHECK(!store->failed());
    const SessionSnapshot* snap = mgr->session("agy");
    CHECK(snap != nullptr);
    if (snap == nullptr) return;
    CHECK(snap->mcp_wait_active);
    CHECK(snap->mcp_wait_nonce == "made-up-nonce");
    CHECK(snap->mcp_preempt_count == 0);
    CHECK(snap->last_mcp_yield_notice.empty());
    CHECK(snap->pending_steers.empty());
    CHECK(notice.empty());
    CHECK(host.last != nullptr && host.last->written.size() == lines_before);
    JsonValue doc;
    CHECK(stored_record(*store, "agy", doc));
    CHECK(doc.get_bool("mcp_wait_active").value_or(false));
    CHECK(doc.get_str("mcp_wait_nonce").value_or("") == "made-up-nonce");
    CHECK(doc.get_u64("mcp_preempt_count").value_or(99) == 0);
}

void refused_account_release() {
    st::MemFs mem;
    std::unique_ptr<st::Store> store;
    CHECK(st::Store::open(mem, "ac-release", st::OpenOptions{}, store).is_ok());
    std::vector<std::string> writes;
    MockProcessHost host([&writes](std::string_view line) {
        writes.emplace_back(line);
        return std::vector<std::string>{};
    });
    std::unique_ptr<DriverSessionManager> mgr;
    CHECK(DriverSessionManager::open(*store, host, "srv-ac", "/nx-after-commit", mgr).is_ok());
    mgr->set_wall_wrapper(pass_through_wall);
    admin_only(*mgr);
    const std::string account = "made-up-shared-account";
    CHECK(mgr->create_or_update_session(made_up_config("sib1", Harness::Mock, account)).is_ok());
    CHECK(mgr->create_or_update_session(made_up_config("sib2", Harness::Mock, account)).is_ok());

    std::uint64_t t2 = 0;
    CHECK(mgr->submit_prompt("sib2", "made-up work", &t2, false, 1).is_ok() && t2 != 0);
    proto::Error limit;
    limit.turn = t2;
    limit.code = proto::ErrorCode::UsageLimit;
    limit.resets_at = 9999;
    host.enqueue_stdout_all(proto::encode_driver_message(limit));
    CHECK(mgr->poll_session("sib2", 0, 1000).is_ok());
    CHECK(mgr->session("sib2")->credits.out() && mgr->session("sib2")->queue.size() == 1);
    CHECK(store->get(CreditsBook::kKind, account).has_value());

    std::uint64_t t1 = 0;
    CHECK(mgr->submit_prompt("sib1", "made-up probe", &t1, false, 1500).is_ok() && t1 != 0);
    CHECK(writes.size() == 2);

    // Every commit is refused (over the payload cap), not failed: the store goes on taking commits after.
    store->set_max_payload_for_test(16);
    proto::Text text;
    text.turn = t1;
    text.delta = "made-up reply";
    host.enqueue_stdout_all(proto::encode_driver_message(text));
    CHECK(mgr->poll_session("sib1", 0, 2000).is_ok());  // the reply goes on
    CHECK(!store->failed());
    CHECK(mgr->session("sib2")->credits.out());
    CHECK(mgr->session("sib2")->driver_down);
    CHECK(store->get(CreditsBook::kKind, account).has_value());
    CHECK(writes.size() == 2);
    JsonValue doc;
    CHECK(stored_record(*store, "sib2", doc) && doc.get_bool("credits_out").value_or(false));

    // The reply was observed even though the store refused the first answer checkpoint.
    CHECK(stored_record(*store, "sib1", doc) && !doc.get_bool("turn_answered").value_or(true));
    store->set_max_payload_for_test(0x7FFFFFFFu);
    CHECK(mgr->poll_session("sib1", 0, 2500).is_ok());
    CHECK(stored_record(*store, "sib1", doc) && doc.get_bool("turn_answered").value_or(false));
    CHECK(mgr->session("sib2")->credits.out() && writes.size() == 2);

    // When sib1's turn ends, the release commits and only then is sib2 woken.
    proto::Done done;
    done.turn = t1;
    done.outcome = proto::Outcome::Ok;
    host.enqueue_stdout_all(proto::encode_driver_message(done));
    CHECK(mgr->poll_session("sib1", 0, 3000).is_ok());
    CHECK(!mgr->session("sib2")->credits.out());
    CHECK(!store->get(CreditsBook::kKind, account).has_value());
    // What its limit cut goes on, once, at its next poll.
    for (std::uint64_t at = 3001; at < 3004; ++at) CHECK(mgr->poll_session("sib2", 0, at).is_ok());
    std::size_t again = 0;
    for (const auto& w : writes) again += w.find("Continue the unfinished request below") != std::string::npos ? 1u : 0u;
    CHECK(again == 1);
    CHECK(stored_record(*store, "sib2", doc) && !doc.get_bool("credits_out").value_or(true));
}

void turn_end_undo_is_exact() {
    st::MemFs mem;
    std::unique_ptr<st::Store> store;
    CHECK(st::Store::open(mem, "ac-undo", st::OpenOptions{}, store).is_ok());
    MockProcessHost host;
    std::unique_ptr<DriverSessionManager> mgr;
    CHECK(DriverSessionManager::open(*store, host, "srv-ac", "/nx-after-commit", mgr).is_ok());
    mgr->set_wall_wrapper(pass_through_wall);
    admin_only(*mgr);
    CHECK(mgr->create_or_update_session(made_up_config("undo", Harness::Mock, "made-up-account")).is_ok());
    std::uint64_t turn = 0;
    CHECK(mgr->submit_prompt("undo", "made-up prompt", &turn, false, 1).is_ok() && turn != 0);
    std::uint64_t queued = 1;
    CHECK(mgr->submit_prompt("undo", "made-up queued prompt", &queued, false, 2).is_ok() && queued == 0);
    proto::Text text;
    text.turn = turn;
    text.delta = "made-up partial reply.";
    host.enqueue_stdout_all(proto::encode_driver_message(text));
    proto::TextEnd end;
    end.turn = turn;
    host.enqueue_stdout_all(proto::encode_driver_message(end));
    CHECK(mgr->poll_session("undo", 0, 3).is_ok());

    const SessionSnapshot before = *mgr->session("undo");
    const bool adapter_active_before = mgr->adapter("undo")->turn_active();
    mem.fail_next_write(4);
    proto::Done done;
    done.turn = turn;
    done.outcome = proto::Outcome::Ok;
    host.enqueue_stdout_all(proto::encode_driver_message(done));
    CHECK(!mgr->poll_session("undo", 0, 4).is_ok());
    CHECK(store->failed());
    const SessionSnapshot& after = *mgr->session("undo");

    CHECK(after.open_turn == before.open_turn && after.open_turn == turn);
    CHECK(after.open_turn_is_peer == before.open_turn_is_peer);
    CHECK(after.open_turn_is_wake == before.open_turn_is_wake);
    CHECK(after.turn_answered == before.turn_answered);
    CHECK(after.turn_errored == before.turn_errored);
    CHECK(after.last_turn_errored == before.last_turn_errored);
    CHECK(after.growing_text == before.growing_text);
    CHECK(after.growing_continuing == before.growing_continuing);
    CHECK(after.transcript.size() == before.transcript.size());
    for (std::size_t i = 0; i < after.transcript.size() && i < before.transcript.size(); ++i) {
        CHECK(after.transcript[i].kind == before.transcript[i].kind);
        CHECK(after.transcript[i].turn == before.transcript[i].turn);
        CHECK(after.transcript[i].text == before.transcript[i].text);
        CHECK(after.transcript[i].peer == before.transcript[i].peer);
    }
    CHECK(after.queue.size() == before.queue.size());
    for (std::size_t i = 0; i < after.queue.size() && i < before.queue.size(); ++i) {
        CHECK(after.queue[i].text == before.queue[i].text);
    }
    CHECK(after.return_owed == before.return_owed);
    CHECK(after.return_carried == before.return_carried);
    CHECK(after.return_sent_count == before.return_sent_count);
    CHECK(after.credits.out() == before.credits.out());
    CHECK(after.sign_in_held == before.sign_in_held);
    CHECK(after.wake_pending == before.wake_pending);
    CHECK(after.mcp_wait_active == before.mcp_wait_active);
    CHECK(after.pending_steers.size() == before.pending_steers.size());
    CHECK(after.in_flight_steers == before.in_flight_steers);
    CHECK(after.delivered_steers == before.delivered_steers);
    CHECK(after.driver_alive == before.driver_alive && after.driver_down == before.driver_down);
    CHECK(mgr->adapter("undo")->turn_active() == adapter_active_before);
    JsonValue doc;
    CHECK(stored_record(*store, "undo", doc) && doc.get_u64("open_turn").value_or(0) == turn);
}

}  // namespace

int main() {
    std::error_code ec;
    std::filesystem::remove_all(account_home(), ec);
    legacy_write_failure_carries_no_evidence();
    preempt_yield_write_fails();
    refused_account_release();
    turn_end_undo_is_exact();
    std::filesystem::remove_all(account_home(), ec);
    if (g_failures != 0) {
        std::fprintf(stderr, "after_commit_test: %d checks failed\n", g_failures);
        return 1;
    }
    std::printf("after_commit_test: all checks passed\n");
    return 0;
}

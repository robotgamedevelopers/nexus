// Row 3.8 (after-commit), area sync, part 2: the session cursor, the command ack and the prompt outbox change memory
// or answer only after their commit (SYNC-2 to SYNC-8 in the row's pull request #2272).
// One check per site. The SessionCursorEngine sites inject the store's payload cap (a Refused commit that leaves the
// store usable, so a later commit could make a refused edit durable) or MemFs fail_next_write (an I/O failure, sticky
// until the store is reopened). Everything is in memory (MemFs, MemoryChannelPair): no real time, sockets, network or
// files. Every name here is made up.
#include "tests/behaviour/v1-parity/after-commit/check.h"

#include "fs.h"
#include "journal.h"
#include "prompt_outbox.h"
#include "session_cursor.h"

#include <cstdint>
#include <memory>
#include <optional>
#include <string>
#include <vector>

namespace {

namespace sync_ns = nexus::app::sync;
namespace store_ns = nexus::app::store;

using Engine = sync_ns::SessionCursorEngine;

// A MemFs whose directory sync fails while fail_dir_sync is set, as the DirectorySync stage of
// app/store/tests/store_test.cpp (FloorFaultFs): the commit's batch is in the synced log when the last step fails,
// so the commit is reported failed (or uncertain) and is there after the reopen.
class DirSyncFailFs final : public store_ns::MemFs {
public:
    bool fail_dir_sync = false;

    store_ns::Status sync_dir(const std::string& dir) override {
        if (fail_dir_sync) return store_ns::Status::failed("after-commit-cursor: injected directory sync failure");
        return store_ns::MemFs::sync_dir(dir);
    }
};

struct Rig {
    store_ns::MemFs fs;
    std::string dir;
    std::unique_ptr<store_ns::Store> store;
    std::unique_ptr<Engine> engine;

    Rig(const char* site, std::string d) : dir(std::move(d)) {
        after_commit::require(store_ns::Store::open(fs, dir, store_ns::OpenOptions{}, store).is_ok(), site, "store open");
        engine = std::make_unique<Engine>(*store);
        after_commit::require(engine->open(false).is_ok(), site, "cursor open");
    }

    // Refuse the next commit (payload cap) without failing the store, as sync_test.cpp's handler-abort test.
    void cap() { store->set_max_payload_for_test(1); }
    void uncap() { store->set_max_payload_for_test(store_ns::Journal::kMaxPayloadBytes); }

    // A fresh engine on the store reopened after a clean reboot: what the store holds.
    std::unique_ptr<Engine> reopened(const char* site) {
        engine.reset();
        (void)store->close();
        store.reset();
        fs.clear_faults();
        fs.clean_reboot();
        after_commit::require(store_ns::Store::open(fs, dir, store_ns::OpenOptions{}, store).is_ok(), site, "store reopen");
        auto fresh = std::make_unique<Engine>(*store);
        after_commit::require(fresh->open(false).is_ok(), site, "cursor reopen");
        return fresh;
    }

    std::optional<sync_ns::Activity> stored_activity(std::uint64_t sid) const {
        const auto rec = store->get(sync_ns::kKindSessionCursor, std::to_string(sid));
        if (!rec) return std::nullopt;
        sync_ns::SessionCursorRecord out;
        if (!sync_ns::decode_session_cursor_record(rec->value, out)) return std::nullopt;
        return out.activity;
    }
};

sync_ns::SessionActivityInputs inputs(std::uint64_t sid, const char* ai) {
    sync_ns::SessionActivityInputs in;
    in.session_id = sid;
    in.ai = ai;
    return in;
}

std::string activity_text(std::optional<sync_ns::Activity> a) {
    return a ? sync_ns::activity_name(*a) : "(no record)";
}

// SYNC-2, app/sync/session_cursor.cpp:763-777 at a172a85b1, SessionCursorEngine::register_session. Applied early:
// the session goes into open_sessions, sessions_ and maybe primary_sessions before the commit and stays on failure.
// The engine's `if (!cursor_->is_open(sid)) register_session(...)` (engine.cpp:2797, 3015) then never retries it.
// Right outcome: a refused registration leaves the session unregistered in memory (so the retry happens) and the AI's
// primary as the store has it.
// Model: AppSyncCursor.tla OpenSession has no failure twin; FailedOpen with split_open violates MemoryMatchesDisk.
void sync2_refused_register_leaves_session_closed() {
    const char* id = "SYNC-2 app/sync/session_cursor.cpp:763-777";
    Rig r(id, "after-commit-cursor-2");
    after_commit::require(r.engine->register_session("alpha", 1, true).is_ok(), id, "register alpha 1");

    // I/O failure: the second tab's registration fails.
    r.fs.fail_next_write(16);
    const bool second_ok = r.engine->register_session("alpha", 2, true).is_ok();
    r.fs.clear_faults();
    after_commit::require(!second_ok, id, "the injected write failure reached register_session(alpha, 2)");
    const bool open2 = r.engine->is_open(2);
    const bool rec2 = r.engine->record_for(2).has_value();
    const std::uint64_t primary_alpha = r.engine->primary_of("alpha");

    // Refused (payload cap): a new AI's first tab.
    Rig q(id, "after-commit-cursor-2b");
    q.cap();
    const bool beta_ok = q.engine->register_session("beta", 7, false).is_ok();
    q.uncap();
    after_commit::require(!beta_ok, id, "the payload cap refused register_session(beta, 7)");
    const bool open7 = q.engine->is_open(7);
    const std::uint64_t primary_beta = q.engine->primary_of("beta");

    const bool ok = !open2 && !rec2 && primary_alpha == 1 && !open7 && primary_beta == 0;
    after_commit::check(id, ok,
                        "a registration whose commit failed leaves the session not open (is_open false, no record) and "
                        "the primary as stored: alpha's primary 1, beta none",
                        "is_open(2)=" + std::to_string(open2) + " record_for(2)=" + std::to_string(rec2) +
                            " primary_of(alpha)=" + std::to_string(primary_alpha) + " is_open(7)=" +
                            std::to_string(open7) + " primary_of(beta)=" + std::to_string(primary_beta));
}

// SYNC-3, app/sync/session_cursor.cpp:894 at a172a85b1, set_session_state assigns sessions_ before its commit.
// Applied early: the refused state stays in memory and the next commit for a sibling tab (flush_ai_cursors_unlocked)
// publishes session_cursor/1 computed from it: a phantom pulse.
// Right outcome: memory and the published cursor stay Idle.
// Model: AppSyncCursor.tla FailedToggleGoal with split_goal violates MemoryMatchesDisk (goalActive = goalDisk).
void sync3_refused_state_is_not_published_by_a_sibling() {
    const char* id = "SYNC-3 app/sync/session_cursor.cpp:894";
    Rig r(id, "after-commit-cursor-3");
    after_commit::require(r.engine->register_session("alpha", 1, true).is_ok(), id, "register alpha 1");
    auto in = inputs(1, "alpha");
    in.open_turn = true;
    r.cap();
    const bool set_ok = r.engine->set_session_state(in).is_ok();
    r.uncap();
    after_commit::require(!set_ok, id, "the payload cap refused set_session_state(open_turn)");
    after_commit::require(r.engine->register_session("alpha", 2, false).is_ok(), id, "sibling register alpha 2");

    const auto mem = r.engine->activity_for(1);
    const auto stored = r.stored_activity(1);
    const bool ok = mem == sync_ns::Activity::Idle && stored == sync_ns::Activity::Idle;
    after_commit::check(id, ok, "session 1 stays Idle in memory and in the stored session_cursor/1",
                        std::string("memory ") + sync_ns::activity_name(mem) + ", stored " + activity_text(stored));
}

// SYNC-4, app/sync/session_cursor.cpp:1373-1376 at a172a85b1, restore_handover. Applied early: the new engine adopts
// the old process's memory over what open() loaded from the store, and rewrites only the session_cursor projections.
// Two ways in: (a) a refused edit carried in the old memory (SYNC-3's phantom), (b) handover bytes older than the
// store (the old engine's memory said open_turn, the store now says idle).
// Right outcome: the store is what the new engine serves: session 1 Idle in memory and in session_cursor/1.
// Model: AppSyncCursor.tla Handover from memory after a failed edit violates MemoryMatchesDisk.
void sync4_handover_never_overrides_the_store() {
    const char* id = "SYNC-4 app/sync/session_cursor.cpp:1373-1376";
    // (a)
    Rig a(id, "after-commit-cursor-4a");
    after_commit::require(a.engine->register_session("alpha", 1, true).is_ok(), id, "a: register alpha 1");
    auto busy = inputs(1, "alpha");
    busy.open_turn = true;
    a.cap();
    const bool a_set = a.engine->set_session_state(busy).is_ok();
    a.uncap();
    after_commit::require(!a_set, id, "a: the payload cap refused set_session_state(open_turn)");
    store_ns::Bytes bytes_a;
    after_commit::require(a.engine->save_handover(bytes_a).is_ok(), id, "a: save_handover");
    auto next_a = a.reopened(id);
    after_commit::require(next_a->restore_handover(store_ns::ByteSpan(bytes_a.data(), bytes_a.size())).is_ok(), id,
                          "a: restore_handover");
    const auto mem_a = next_a->activity_for(1);
    const auto stored_a = a.stored_activity(1);

    // (b)
    Rig b(id, "after-commit-cursor-4b");
    after_commit::require(b.engine->register_session("alpha", 1, true).is_ok(), id, "b: register alpha 1");
    after_commit::require(b.engine->set_session_state(busy).is_ok(), id, "b: open_turn committed");
    store_ns::Bytes bytes_b;
    after_commit::require(b.engine->save_handover(bytes_b).is_ok(), id, "b: save_handover");
    after_commit::require(b.engine->set_session_state(inputs(1, "alpha")).is_ok(), id, "b: idle committed");
    auto next_b = std::make_unique<Engine>(*b.store);
    after_commit::require(next_b->open(false).is_ok(), id, "b: new engine open");
    after_commit::require(next_b->restore_handover(store_ns::ByteSpan(bytes_b.data(), bytes_b.size())).is_ok(), id,
                          "b: restore_handover");
    const auto mem_b = next_b->activity_for(1);
    const auto stored_b = b.stored_activity(1);

    const bool ok = mem_a == sync_ns::Activity::Idle && stored_a == sync_ns::Activity::Idle &&
                    mem_b == sync_ns::Activity::Idle && stored_b == sync_ns::Activity::Idle;
    after_commit::check(id, ok,
                        "after restore_handover session 1 is what the store says (Idle) in memory and in "
                        "session_cursor/1, both for a refused edit (a) and for handover bytes older than the store (b)",
                        std::string("(a) memory ") + sync_ns::activity_name(mem_a) + ", stored " + activity_text(stored_a) +
                            "; (b) memory " + sync_ns::activity_name(mem_b) + ", stored " + activity_text(stored_b));
}

void pump(sync_ns::ServerSync& srv, sync_ns::WindowSync& win, int rounds = 8) {
    // Tick results are not asserted: after an injected fault the store may refuse writes.
    for (int i = 0; i < rounds; ++i) {
        (void)win.tick();
        (void)srv.tick();
        (void)win.tick();
    }
}

// SYNC-5, app/sync/server_sync.cpp:913-924 and 941 at a172a85b1. Applied early: the handler fills the CommandResult
// (its success payload) inside the transaction lambda, and the failure branch keeps that payload when the commit is
// refused. The window gets accepted=false, code Failed, with the bytes of a success answer for a command that did
// not run, and the durable Failed record keeps them for a resend.
// Right outcome: the Failed ack carries the store's reason, never the handler's success payload.
void sync5_failed_ack_never_carries_the_success_payload() {
    const char* id = "SYNC-5 app/sync/server_sync.cpp:913-924,941";
    store_ns::MemFs fs;
    std::unique_ptr<store_ns::Store> st;
    after_commit::require(store_ns::Store::open(fs, "after-commit-cursor-5", store_ns::OpenOptions{}, st).is_ok(), id,
                          "store open");
    // Room for the command and its dedup record, not for the 8 KiB put the handler makes (sync_test.cpp:2147).
    st->set_max_payload_for_test(4096);

    sync_ns::MemoryChannelPair pair;
    int calls = 0;
    sync_ns::ServerSync srv(*st, pair.server_side());
    srv.set_command_handler([&](const sync_ns::SyncCommand&, store_ns::Transaction& tx, sync_ns::CommandResult& res) {
        ++calls;
        auto s = tx.put("after_commit_cmds", "big", store_ns::Bytes(8192, static_cast<std::uint8_t>('x')));
        if (!s.is_ok()) return s;
        res.accepted = true;
        res.code = 0;
        const std::string ok = "made-up success answer";
        res.payload.assign(ok.begin(), ok.end());
        return store_ns::Status::ok();
    });
    after_commit::require(srv.start().is_ok(), id, "server start");
    sync_ns::WindowOptions wopts;
    wopts.client_id = "made-up-window";
    wopts.client_epoch = 21u;
    sync_ns::WindowSync win(pair.window_side(), wopts);
    pump(srv, win);
    std::uint64_t seq = 0;
    const std::string body = "made-up command";
    after_commit::require(win.send_command("op", store_ns::Bytes(body.begin(), body.end()), &seq).is_ok(), id,
                          "send command");
    pump(srv, win);
    after_commit::require(calls == 1, id, "the handler ran once");
    const auto ack = win.take_command_result(seq);
    after_commit::require(ack.has_value() && !ack->accepted &&
                              ack->code == static_cast<std::uint32_t>(sync_ns::Code::Failed),
                          id, "the refused commit was acknowledged Failed");
    const std::string payload(ack->payload.begin(), ack->payload.end());
    const bool ok = payload.find("made-up success answer") == std::string::npos &&
                    payload.find("exceeds limit") != std::string::npos;
    after_commit::check(id, ok, "the Failed ack carries the store's reason (\"... exceeds limit ...\")",
                        "the Failed ack's payload is \"" + payload + "\"");
}

// SYNC-6, app/sync/prompt_outbox.cpp:486-506 at a172a85b1, claim_next_queued_prompt. A claim whose commit is
// uncertain (the batch is in the synced log, the directory sync failed) is taken as not claimed: nothing is
// dispatched, yet after the reopen the row is Dispatching, so recovery marks it "dispatch_uncertain" and erases it.
// The prompt was never handed to a driver and is never delivered.
// Right outcome: after the restart the prompt is dispatched once and nothing is reported uncertain.
void sync6_uncertain_claim_still_delivers_the_prompt() {
    const char* id = "SYNC-6 app/sync/prompt_outbox.cpp:486-506";
    const std::string dir = "after-commit-cursor-6";
    DirSyncFailFs fs;
    std::unique_ptr<store_ns::Store> st;
    after_commit::require(store_ns::Store::open(fs, dir, store_ns::OpenOptions{}, st).is_ok(), id, "store open");
    {
        sync_ns::MemoryChannelPair pair;
        sync_ns::ServerSync srv(*st, pair.server_side());
        srv.set_command_handler(sync_ns::make_submit_prompt_command_handler(
            [](const sync_ns::SyncCommand&, const sync_ns::SubmitPromptRequest& req,
               store_ns::Transaction&) -> sync_ns::Status {
                if (req.session_id != "1") return sync_ns::Status::make(sync_ns::Code::NotFound, "unknown session");
                return sync_ns::Status::ok();
            }));
        after_commit::require(srv.start().is_ok(), id, "server start");
        sync_ns::WindowOptions wopts;
        wopts.client_id = "made-up-window";
        wopts.client_epoch = 77u;
        sync_ns::WindowSync win(pair.window_side(), wopts);
        after_commit::require(win.send_hello().is_ok(), id, "window hello");
        pump(srv, win);
        std::uint64_t seq = 0;
        after_commit::require(win.send_command(sync_ns::kCmdSessionSubmitPrompt,
                                               sync_ns::encode_submit_prompt_payload({"1", "made-up prompt"}), &seq)
                                  .is_ok(),
                              id, "send session.submit_prompt");
        pump(srv, win);
        const auto ack = win.take_command_result(seq);
        after_commit::require(ack.has_value() && ack->accepted, id, "the prompt was accepted into the outbox");
        srv.stop();
    }

    fs.fail_dir_sync = true;
    std::optional<sync_ns::PromptOutboxRecord> claimed;
    const bool claim_ok = sync_ns::claim_next_queued_prompt(*st, claimed).is_ok();
    after_commit::require(!claim_ok && st->failed(), id, "the injected directory-sync failure reached the claim's commit");

    (void)st->close();
    st.reset();
    fs.fail_dir_sync = false;
    fs.crash(store_ns::MemFs::CrashPlan{});
    after_commit::require(store_ns::Store::open(fs, dir, store_ns::OpenOptions{}, st).is_ok(), id, "store reopen");
    bool landed = false;
    for (const auto& row : st->list(sync_ns::kKindPromptOutbox, "p/")) {
        sync_ns::PromptOutboxRecord rec;
        if (sync_ns::decode_prompt_outbox_record(row.value, rec) && rec.state == sync_ns::PromptOutboxState::Dispatching) {
            landed = true;
        }
    }
    after_commit::require(landed, id, "the uncertain claim is durable (Dispatching) after the reopen");

    std::size_t uncertain = 0;
    after_commit::require(sync_ns::recover_prompt_outbox(*st, nullptr, &uncertain).is_ok(), id, "recover");
    std::vector<std::string> dispatched;
    after_commit::require(sync_ns::drain_prompt_outbox(
                              *st,
                              [&](const sync_ns::PromptOutboxRecord& rec) -> sync_ns::PromptDispatchOutcome {
                                  dispatched.push_back(rec.prompt);
                                  return sync_ns::PromptDispatchOutcome{true, 1u, "", ""};
                              },
                              nullptr, nullptr)
                              .is_ok(),
                          id, "drain");
    const bool ok = uncertain == 0u && dispatched == std::vector<std::string>{"made-up prompt"};
    after_commit::check(id, ok,
                        "a prompt whose claim was uncertain (never handed to a driver) is dispatched once after the "
                        "restart and is not reported dispatch_uncertain",
                        "uncertain=" + std::to_string(uncertain) + " dispatched=" + std::to_string(dispatched.size()));
}

// SYNC-7, app/sync/session_cursor.cpp:911-930 (blank_slate) and 954-958 (prompted_by_person) at a172a85b1. Applied
// early: the stop (or its end) is in memory before the commit and stays on failure; register_session then copies the
// refused stop into a new tab and writes it durably.
// Right outcome: a refused blank_slate leaves alpha not stopped, in memory and after a reopen (with a second tab
// registered in between); a refused prompted_by_person leaves alpha stopped.
// Model: AppSyncCursor.tla FailedBlankSlate with the stop applied violates MemoryMatchesDisk (stopped = stoppedDisk).
void sync7_refused_stop_and_unstop_keep_memory() {
    const char* id = "SYNC-7 app/sync/session_cursor.cpp:911-930,954-958";
    Rig r(id, "after-commit-cursor-7");
    after_commit::require(r.engine->register_session("alpha", 1, true).is_ok(), id, "register alpha 1");
    r.cap();
    const bool stop_ok = r.engine->blank_slate("alpha").is_ok();
    r.uncap();
    after_commit::require(!stop_ok, id, "the payload cap refused blank_slate(alpha)");
    const bool mem_stopped = r.engine->stopped("alpha");
    after_commit::require(r.engine->register_session("alpha", 2, false).is_ok(), id, "register alpha 2");
    auto fresh = r.reopened(id);
    const bool disk_stopped = fresh->stopped("alpha");

    Rig m(id, "after-commit-cursor-7b");
    after_commit::require(m.engine->register_session("alpha", 1, true).is_ok(), id, "mirror: register alpha 1");
    after_commit::require(m.engine->blank_slate("alpha").is_ok(), id, "mirror: blank_slate committed");
    m.cap();
    const bool unstop_ok = m.engine->prompted_by_person("alpha").is_ok();
    m.uncap();
    after_commit::require(!unstop_ok, id, "the payload cap refused prompted_by_person(alpha)");
    const bool mirror_stopped = m.engine->stopped("alpha");

    const bool ok = !mem_stopped && !disk_stopped && mirror_stopped;
    after_commit::check(id, ok,
                        "a refused blank_slate leaves alpha not stopped (memory, and the store after a sibling tab "
                        "registers); a refused prompted_by_person leaves it stopped",
                        "after refused stop: memory stopped=" + std::to_string(mem_stopped) +
                            ", reopened stopped=" + std::to_string(disk_stopped) +
                            "; after refused unstop: stopped=" + std::to_string(mirror_stopped));
}

// SYNC-8, app/sync/session_cursor.cpp:982-1207 at a172a85b1: the credits, meter, agents, wake, ownership and ssh
// setters edit memory before their commit and keep the edit on failure. A phantom wake, declaration or ssh job pulses
// the tab blue, a phantom credits mark shows the AI out of credits, and the next sibling commit makes it durable.
// Right outcome: every refused setter leaves memory as the store has it: the engine's handover bytes (its whole
// ledger, sessions, credits book and agents) equal those of a fresh engine opened on the same store, and a refused
// meter is not in memory.
// Model: AppSyncCursor.tla StepSelfWake / ToggleRetry / StepOwn / StepSsh / ToggleCredits with a failure twin.
void sync8_refused_setters_keep_memory() {
    const char* id = "SYNC-8 app/sync/session_cursor.cpp:982-1207";
    struct Case {
        const char* name;
        void (*before)(Engine&);  // committed set-up
        bool (*refused)(Engine&); // the call made under the payload cap
    };
    static const Case cases[] = {
        {"schedule_wake", [](Engine&) {},
         [](Engine& e) { return e.schedule_wake({"w1", "alpha", "alpha", 0, 0, false, false}).is_ok(); }},
        {"set_wake_retry", [](Engine& e) { (void)e.schedule_wake({"w1", "alpha", "alpha", 0, 60000, false, false}); },
         [](Engine& e) { return e.set_wake_retry("w1", true).is_ok(); }},
        {"mark_wake_delivered", [](Engine& e) { (void)e.schedule_wake({"w1", "alpha", "alpha", 0, 0, false, false}); },
         [](Engine& e) { return e.mark_wake_delivered("w1").is_ok(); }},
        {"declare_ownership", [](Engine&) {},
         [](Engine& e) { return e.declare_ownership({"o1", "alpha", 0, "made-up work", false}).is_ok(); }},
        {"release_ownership", [](Engine& e) { (void)e.declare_ownership({"o1", "alpha", 0, "made-up work", false}); },
         [](Engine& e) { return e.release_ownership("o1").is_ok(); }},
        {"start_ssh_job", [](Engine&) {}, [](Engine& e) { return e.start_ssh_job({"s1", 1, false, false}).is_ok(); }},
        {"finish_ssh_job", [](Engine& e) { (void)e.start_ssh_job({"s1", 1, false, false}); },
         [](Engine& e) { return e.finish_ssh_job("s1").is_ok(); }},
        {"collect_ssh_job", [](Engine& e) { (void)e.start_ssh_job({"s1", 1, false, false}); },
         [](Engine& e) { return e.collect_ssh_job("s1").is_ok(); }},
        {"set_account_credits_out", [](Engine&) {},
         [](Engine& e) { return e.set_account_credits_out("made-up-account", 99).is_ok(); }},
        {"clear_account_credits_out", [](Engine& e) { (void)e.set_account_credits_out("made-up-account", 99); },
         [](Engine& e) { return e.clear_account_credits_out("made-up-account").is_ok(); }},
        {"set_session_agents", [](Engine&) {},
         [](Engine& e) {
             sync_ns::SessionAgentsRecord agents;
             agents.session_id = 1;
             agents.total_agents = 3;
             return e.set_session_agents(agents).is_ok();
         }},
    };
    std::vector<std::string> kept;
    int n = 0;
    for (const Case& c : cases) {
        Rig r(id, "after-commit-cursor-8-" + std::to_string(n++));
        auto base = inputs(1, "alpha");
        base.account = "made-up-account";
        after_commit::require(r.engine->register_session("alpha", 1, true).is_ok(), id, "register alpha 1");
        after_commit::require(r.engine->set_session_state(base).is_ok(), id, "alpha 1 on made-up-account");
        c.before(*r.engine);
        store_ns::Bytes before_bytes;
        after_commit::require(r.engine->save_handover(before_bytes).is_ok(), id, "handover before");
        r.cap();
        const bool call_ok = c.refused(*r.engine);
        r.uncap();
        after_commit::require(!call_ok, id, std::string("the payload cap refused ") + c.name);
        store_ns::Bytes mem_bytes;
        after_commit::require(r.engine->save_handover(mem_bytes).is_ok(), id, "handover after");
        Engine fresh(*r.store);
        after_commit::require(fresh.open(false).is_ok(), id, "fresh engine open");
        store_ns::Bytes disk_bytes;
        after_commit::require(fresh.save_handover(disk_bytes).is_ok(), id, "fresh handover");
        // Guard: a fresh engine reads back exactly what memory held before the refused call.
        after_commit::require(disk_bytes == before_bytes, id, std::string("fresh engine matches memory before ") + c.name);
        if (mem_bytes != disk_bytes) kept.push_back(c.name);
    }
    {
        Rig r(id, "after-commit-cursor-8-meter");
        after_commit::require(r.engine->register_session("alpha", 1, true).is_ok(), id, "register alpha 1");
        sync_ns::SessionMeter meter;
        meter.session_id = 1;
        meter.context_used = 5;
        r.cap();
        const bool call_ok = r.engine->set_session_meter(meter).is_ok();
        r.uncap();
        after_commit::require(!call_ok, id, "the payload cap refused set_session_meter");
        if (r.engine->meter_for(1).has_value()) kept.push_back("set_session_meter");
    }

    std::string got;
    for (const auto& k : kept) got += (got.empty() ? "" : ", ") + k;
    after_commit::check(id, kept.empty(), "every refused setter leaves memory as the store has it",
                        "memory kept the refused edit of: " + got);
}

}  // namespace

int main() {
    sync2_refused_register_leaves_session_closed();
    sync3_refused_state_is_not_published_by_a_sibling();
    sync4_handover_never_overrides_the_store();
    sync5_failed_ack_never_carries_the_success_payload();
    sync6_uncertain_claim_still_delivers_the_prompt();
    sync7_refused_stop_and_unstop_keep_memory();
    sync8_refused_setters_keep_memory();
    return after_commit::finish("v1_parity_after_commit_cursor");
}

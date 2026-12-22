// Row 3.8 (after-commit), area sync: a command's outcome is told to the window only when the store knows it.
// One check per chosen site of the row 3.8 sweep (its pull request lists every site). Everything is in memory (MemFs, MemoryChannelPair):
// no real time, sockets, network or files. Every name here is made up.
#include "tests/behaviour/v1-parity/after-commit/check.h"

#include "fs.h"
#include "prompt_outbox.h"

#include <cstdint>
#include <memory>
#include <optional>
#include <string>

namespace {

namespace sync_ns = nexus::app::sync;
namespace store_ns = nexus::app::store;

// A MemFs whose directory sync fails while fail_dir_sync is set, as the DirectorySync stage of
// app/store/tests/store_test.cpp:810-835 (FloorFaultFs). The journal publishes a commit's floor by syncing the log,
// writing log.floor.tmp, renaming it and syncing the directory (app/store/journal.cpp:451-472). When the last step
// fails the batch is already in the synced log: the commit returns Failed ("commit outcome uncertain") and the
// store refuses writes until it is reopened. After the reopen the batch is there (store_test.cpp:853-863).
class DirSyncFailFs final : public store_ns::MemFs {
public:
    bool fail_dir_sync = false;

    store_ns::Status sync_dir(const std::string& dir) override {
        if (fail_dir_sync) return store_ns::Status::failed("after-commit-sync: injected directory sync failure");
        return store_ns::MemFs::sync_dir(dir);
    }
};

void pump(sync_ns::ServerSync& srv, sync_ns::WindowSync& win, int rounds = 8) {
    // As prompt_outbox_test.cpp:25-30: tick results are not asserted, since after the injected fault the
    // store refuses writes.
    for (int i = 0; i < rounds; ++i) {
        (void)win.tick();
        (void)srv.tick();
        (void)win.tick();
    }
}

// SYNC-1, app/sync/server_sync.cpp:913-955 (ack sent at 967) at a172a85b1, ServerSync::handle_command for
// session.submit_prompt (handler app/sync/prompt_outbox.cpp:422-429). Applied early: a commit that returns Failed is
// taken as one that left nothing behind (928, 939-940). The window gets a definite Failed ack, the seq is consumed in
// memory only (951), and after the reopen the outbox row and an accepted dedup record are durable, so the prompt runs.
// Right outcome (chosen): the window is never told Failed for a commit whose outcome the store does not know. It is
// told nothing yet (the command stays pending and the resend after the restart gets the durable answer) or told
// it is uncertain. The other option, "a prompt told Failed is not delivered after the reopen", cannot be built: when
// the ack is sent the store refuses every write until reopen, so "told Failed" cannot be recorded anywhere that
// survives.
// Model: AppSync.tla ServerExecCmd (333-406) has no branch where a failed transaction lands. Reversed witness: a
// branch that makes srvOutcome[<<e,c>>] = "ok" durable while ackWire gets [c, "failed"] must violate
// NoPhantomFailure (an ack "failed" => the outcome is not "ok").
void sync1_uncertain_prompt_commit_is_not_told_failed() {
    const char* id = "SYNC-1 app/sync/server_sync.cpp:913-955,967";
    const std::string dir = "after-commit-sync-1";

    DirSyncFailFs fs;
    std::unique_ptr<store_ns::Store> st;
    after_commit::require(store_ns::Store::open(fs, dir, store_ns::OpenOptions{}, st).is_ok(), id, "store open");
    // One committed write first, as store_test.cpp:842, so the fault lands on a store that already has a published floor.
    after_commit::require(st->transact([](store_ns::Transaction& tx) {
                              return tx.put("after_commit_sync_warm", "made-up", store_ns::Bytes(1u, static_cast<std::uint8_t>(0x78)));
                          }).is_ok(),
                          id, "first commit");

    // Setup as prompt_outbox_test.cpp:122-152.
    sync_ns::MemoryChannelPair pair;
    auto srv = std::make_unique<sync_ns::ServerSync>(*st, pair.server_side());
    srv->set_command_handler(sync_ns::make_submit_prompt_command_handler(
        [](const sync_ns::SyncCommand& cmd, const sync_ns::SubmitPromptRequest& req,
           store_ns::Transaction&) -> sync_ns::Status {
            if (cmd.client_id != "made-up-window") return sync_ns::Status::make(sync_ns::Code::Refused, "not owner");
            if (req.session_id != "1") return sync_ns::Status::make(sync_ns::Code::NotFound, "unknown session");
            return sync_ns::Status::ok();
        }));
    after_commit::require(srv->start().is_ok(), id, "server start");

    sync_ns::WindowOptions wopts;
    wopts.client_id = "made-up-window";
    wopts.client_epoch = 77u;
    sync_ns::WindowSync win(pair.window_side(), wopts);
    after_commit::require(win.send_hello().is_ok(), id, "window hello");
    pump(*srv, win);
    after_commit::require(win.ready(), id, "window ready before the fault");

    fs.fail_dir_sync = true;
    std::uint64_t seq = 0;
    after_commit::require(win.send_command(sync_ns::kCmdSessionSubmitPrompt,
                                           sync_ns::encode_submit_prompt_payload({"1", "made-up prompt"}), &seq)
                              .is_ok(),
                          id, "send session.submit_prompt");
    pump(*srv, win);
    after_commit::require(st->failed(), id, "the injected directory-sync failure reached the prompt's commit");

    const std::optional<sync_ns::CommandResult> ack = win.take_command_result(seq);
    const bool told_failed =
        ack.has_value() && !ack->accepted && ack->code == static_cast<std::uint32_t>(sync_ns::Code::Failed);

    // Restart: the server goes, the store is closed, the machine loses what was not synced, the store reopens.
    srv->stop();
    srv.reset();
    (void)st->close();
    st.reset();
    fs.fail_dir_sync = false;
    fs.crash(store_ns::MemFs::CrashPlan{});
    after_commit::require(store_ns::Store::open(fs, dir, store_ns::OpenOptions{}, st).is_ok(), id, "store reopen");
    const bool prompt_durable = !st->list(sync_ns::kKindPromptOutbox, "p/").empty();
    // The site is about a commit that landed although it was reported failed. Without that the injection missed.
    after_commit::require(prompt_durable, id, "the uncertain commit's outbox row is durable after the reopen");

    after_commit::check(id, !told_failed,
                        "a submitted prompt whose commit outcome is uncertain (it is in the outbox after the reopen and "
                        "will be dispatched) is not acknowledged to the window as Failed: no ack yet, or an uncertain one",
                        told_failed ? "the window was told Failed (code " + std::to_string(ack->code) +
                                          "), yet the prompt is durable in the outbox after the reopen and will run"
                                    : "not told Failed");
}

}  // namespace

int main() {
    sync1_uncertain_prompt_commit_is_not_told_failed();
    return after_commit::finish("v1_parity_after_commit_sync");
}

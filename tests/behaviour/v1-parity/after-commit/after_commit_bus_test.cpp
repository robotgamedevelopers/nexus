// Roadmap row 3.8, area bus: what the bus has told a driver or a caller must match what its store committed.
// Sweep of row 3.8 (its pull request lists every site): BUS-1, BUS-2. Every check asserts the right outcome; both
// failed on v2 before row 3.8's bus fix (a refused finish is kept and recorded later; a note and its files are one
// commit).
// No real time (ManualClock), no sockets, no network; the store is MemoryStoreBackend or an A2 Store on MemFs.
// Every name here is made up.
#include "tests/behaviour/v1-parity/after-commit/check.h"

#include "app/broker/board_bus_host.h"
#include "app/bus/bus.h"
#include "app/engine/engine.h"
#include "app/store/fs.h"
#include "app/store/store.h"

#include <algorithm>
#include <cstdint>
#include <functional>
#include <memory>
#include <atomic>
#include <filesystem>
#include <fstream>
#include <system_error>
#include <string>
#include <vector>

namespace {

namespace bus = nexus::app::bus;
namespace broker = nexus::app::broker;
namespace engine = nexus::app::engine;
namespace store = nexus::app::store;

constexpr const char* kGuid = "0193a6f2-4c1e-7d3b-9a52-61f0c8e2b7a4";

// A keyed bus store that refuses the next commit once armed (the FinishStore of app/bus/tests/bus_test.cpp:176-186,
// keyed as production is). MemoryStoreBackend is final, so it is wrapped, not derived from.
class FailNextCommitStore final : public bus::StoreBackend {
public:
    bus::MemoryStoreBackend data;
    bool fail_next = false;
    int injected = 0;

    bus::Status load(bus::StoredState& out) override { return data.load(out); }
    bus::Status commit(std::uint64_t expected_version, const bus::StoredState& next) override {
        if (take_fault()) return bus::Status::Refused("write_failed", "injected: the store refused this commit");
        return data.commit(expected_version, next);
    }
    bool supports_keyed() const override { return data.supports_keyed(); }
    bool peek_keyed_version(std::uint64_t& out_version) const override { return data.peek_keyed_version(out_version); }
    bus::Status load_keyed(bus::KeyedSnapshot& out) override { return data.load_keyed(out); }
    bus::Status commit_keyed(std::uint64_t expected_meta_version, const bus::KeyedDelta& delta) override {
        if (take_fault()) return bus::Status::Refused("write_failed", "injected: the store refused this commit");
        return data.commit_keyed(expected_meta_version, delta);
    }

private:
    bool take_fault() {
        if (!fail_next) return false;
        fail_next = false;
        ++injected;
        return true;
    }
};

// A live driver that accepts every turn. On the first delivery it arms the store, so the bus's next commit (the
// finish that records the delivery, BusEngine::record_finish_locked) is refused. Its probe says StillPending: the
// driver lives on (app/engine/engine.cpp's EngineBusWakeSink::probe_attempt answers the same for a live driver).
class AcceptingDriver final : public bus::WakeSink {
public:
    explicit AcceptingDriver(FailNextCommitStore& s) : store_(s) {}
    std::vector<bus::WakeDeliveryRequest> delivered;

    bus::WakeDeliveryOutcome deliver(const bus::WakeDeliveryRequest& req) override {
        delivered.push_back(req);
        if (delivered.size() == 1) store_.fail_next = true;
        return bus::WakeDeliveryOutcome{bus::WakeDeliveryOutcome::Kind::AcceptedInTurn,
                                        "vt-" + std::to_string(delivered.size()), "accepted"};
    }
    ReconcileProbe probe_attempt(std::uint64_t, std::uint64_t, const std::string&) override {
        return ReconcileProbe::StillPending;
    }

private:
    FailNextCommitStore& store_;
};

// BUS-1 (audit 06 M1). Site (at a172a85b1): app/bus/bus.cpp:1755 `sink_.deliver(scratch.req)` between the take
// commit (:1553, which marks TakenPending at :1706) and the finish commit (:1763; on failure :1821-1827).
// The flaw: the driver is given the prompt before the bus commits the delivery. A refused finish left the message
// TakenPending, and the take guard (:1587-1592) held every later message to that tab until the driver exited.
// The fix (row 3.8 part 2): the bus keeps the driver's answer and records it with the tab's next commit
// (BusEngine::record_unrecorded_finish_locked), before anything else is taken.
// Right outcome: m1, which the driver has, was given exactly once and reads DELIVERED (the delivery is on record), and
// once the store writes again the tab's next message (m2) is given, once. Dropping the take guard alone does not pass:
// m1 would not read DELIVERED, or would be given again.
// Model: AppBus.tla FinishFailsSet / RecordFinishSet (AppBusFinish.cfg); witness finishforget (the answer forgotten)
// violates OneTurnPerMessage.
void bus1_failed_finish_holds_the_tab() {
    FailNextCommitStore st;
    bus::ManualClock clock(1'796'000'000'000ull);
    bus::BuiltinSecretScanner scanner;
    AcceptingDriver driver(st);
    bus::BusEngine b(st, clock, scanner, driver);

    after_commit::require(b.init_home(kGuid).ok, "BUS-1", "init_home");
    after_commit::require(b.add_ai("alder").ok && b.add_ai("birch").ok, "BUS-1", "add_ai alder, birch");
    std::uint64_t from = 0, to = 0;
    after_commit::require(b.open_session("alder", from).ok && b.open_session("birch", to).ok, "BUS-1",
                          "open_session alder, birch");

    const bus::SendReceipt m1 = b.send(bus::SendRequest{from, {}, "birch", "first", "one", {}, {}});
    after_commit::require(m1.status.ok && m1.stage == bus::MessageStage::Queued, "BUS-1", "send m1 queued");
    const bus::DispatchReport first = b.dispatch_session(to);
    after_commit::require(driver.delivered.size() == 1 && st.injected == 1, "BUS-1",
                          "m1 given to the driver and the commit after deliver refused (attempted=" +
                              std::to_string(first.attempted_messages) + ")");

    const bus::SendReceipt m2 = b.send(bus::SendRequest{from, {}, "birch", "second", "two", {}, {}});
    after_commit::require(m2.status.ok, "BUS-1", "send m2 after the store writes again");
    const bus::DispatchReport second = b.dispatch_session(to);

    // Count the driver calls that carried each message: m1 must have been given exactly once (no second delivery of a
    // turn the driver already has), and m2 once, after it.
    auto given = [&driver](const std::string& id) {
        std::size_t n = 0;
        for (const auto& req : driver.delivered) {
            n += static_cast<std::size_t>(std::count(req.message_ids.begin(), req.message_ids.end(), id));
        }
        return n;
    };
    const std::size_t m1_given = given(m1.message_id);
    const std::size_t m2_given = given(m2.message_id);
    const std::string m1_status = b.delivery_status("alder", m1.message_id);
    const bool m1_delivered = m1_status.rfind("DELIVERED ", 0) == 0;
    after_commit::check("BUS-1 app/bus/bus.cpp:1755", m1_given == 1 && m1_delivered && m2_given == 1,
                        "m1 was given exactly once and reads DELIVERED; the next dispatch gives m2 once; the tab is not "
                        "held behind m1",
                        "next dispatch attempted " + std::to_string(second.attempted_messages) + " message(s); m1 given " +
                            std::to_string(m1_given) + "x, m2 given " + std::to_string(m2_given) + "x; m1 reads \"" +
                            m1_status + "\"");
}

// BUS-2. Site (at a172a85b1): app/broker/board_bus_host.cpp:148-150 `(void)bus_.board_take(ai, id); unstage();` after
// the file move (:138-147) failed. The flaw: the note was committed to the board (:130) before its files were under its
// id, and the undo's result was ignored; a failed write leaves the store refusing every commit, so the undo always
// failed and the note stayed on the board without its files after the poster was told nothing was posted.
// The fix (row 3.8 part 2, and the files beside the store since): a note's files are whole on disk before its one store
// commit names them. This check refuses that one commit.
// Right outcome: the answer says nothing was posted, the board holds no open note by the poster, and no file of it is
// kept, on disk or in the store.
// Model: AppBus.tla BoardPost(n) is one step; witness postbeforefiles (the note first, its files moved by a later step
// that may be refused) violates OpenNoteHasFiles.
void bus2_failed_file_move_leaves_the_note() {
    store::MemFs fs;
    after_commit::require(fs.make_dir("/after-commit-bus").is_ok(), "BUS-2", "MemFs make_dir");
    std::unique_ptr<store::Store> st;
    after_commit::require(store::Store::open(fs, "/after-commit-bus", store::OpenOptions{}, st).is_ok() && st != nullptr,
                          "BUS-2", "Store::open on MemFs");
    engine::A2StoreBusBackend backend(*st);
    bus::ManualClock clock(1'796'000'000'000ull);
    bus::BuiltinSecretScanner scanner;
    bus::NullWakeSink sink;
    bus::BusEngine b(backend, clock, scanner, sink);
    after_commit::require(b.init_home(kGuid).ok, "BUS-2", "init_home");
    after_commit::require(b.add_ai("ada").ok, "BUS-2", "add_ai ada");
    broker::BusBoardHost host(b, *st);
    const std::filesystem::path root = std::filesystem::current_path() / "after-commit-board";
    std::error_code ec;
    std::filesystem::remove_all(root, ec);
    std::filesystem::create_directories(root / "work", ec);
    std::ofstream(root / "work" / "notes.txt") << "hello";
    std::string why;
    after_commit::require(host.open_files((root / "notes" / "files").string(), why) && why.empty(), "BUS-2",
                          "the board's file directory: " + why);
    std::unique_ptr<broker::BoardFiles::Stage> stage = host.files()->stage(why);
    after_commit::require(stage != nullptr, "BUS-2", "stage: " + why);
    const std::atomic<bool> go_on{false};
    broker::ConfinedCopy copied;
    after_commit::require(stage->add((root / "work").string(), "notes.txt", "notes.txt", 100, go_on, copied) &&
                              stage->sync(),
                          "BUS-2", "staging the file: " + copied.why);

    // Every write from here on fails, so the first commit inside post() is refused. post() is the only thing that runs,
    // so a failed store afterwards means the fault fired there. (A fault armed from the step observer cannot do this:
    // MemFs calls it after a step succeeds, and after the one commit's rename only its directory sync is left.)
    int renames = 0;
    fs.set_step_observer([&renames](const char* what, const std::string&) {
        if (std::string(what) == "rename") ++renames;
    });
    fs.fail_next_write(1000);

    std::string id;
    const bool posted = host.post("ada", "", "plan for the week",
                                  {broker::BoardFileInfo{"notes.txt", copied.size, copied.sha256,
                                                         stage->place("notes.txt"), {}}},
                                  stage.get(), id, why);
    stage.reset();
    host.files()->remove_doomed();
    fs.set_step_observer({});
    after_commit::require(st->failed() && renames == 0, "BUS-2",
                          "the injected write fault never refused post()'s commit (renames=" + std::to_string(renames) +
                              ", store failed=" + std::string(st->failed() ? "yes" : "no") + ")");

    bus::BusState state;
    after_commit::require(b.snapshot_checked(state).ok, "BUS-2", "bus state readable after post");
    std::vector<std::string> open_ids;
    for (const bus::BoardNote& n : state.board) {
        if (n.author_ai == "ada" && n.taken_by.empty()) open_ids.push_back(n.id);
    }
    std::size_t records = st->list(broker::BusBoardHost::kAttachmentKind).size();
    for (const auto& e : std::filesystem::directory_iterator(root / "notes" / "files", ec)) {
        (void)e;
        ++records;
    }
    const bool told_nothing = !posted && why.find("Nothing was posted") != std::string::npos;
    const bool ok = told_nothing && open_ids.empty() && records == 0;
    const std::string got = std::string(posted ? "post answered ok" : "post answered \"" + why + "\"") + "; " +
                            std::to_string(open_ids.size()) + " open note(s) by ada on the board; " +
                            std::to_string(records) + " kept file(s) of it";
    after_commit::check("BUS-2 app/broker/board_bus_host.cpp:149", ok,
                        "told nothing was posted, no open note by ada is on the board, and no file of it is "
                        "kept",
                        got);
}

}  // namespace

int main() {
    bus1_failed_finish_holds_the_tab();
    bus2_failed_file_move_leaves_the_note();
    return after_commit::finish("v1_parity_after_commit_bus");
}

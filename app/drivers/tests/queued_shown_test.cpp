// A queued prompt whose transcript entry is written already (SessionSnapshot::QueuedPrompt::shown, row 5.3: what the
// importer's gate gives a driver once v1 is stopped) opens its turn with no second entry; one not shown adds its entry
// as always. The record a release writes is read here as the manager reads one after a restart: v1's open turn cut
// (RETURNED owed), then the queue drains in order.
//
//   record     the shown flag is carried in the session record (only when set) and read back; a record without it
//              reads not shown
//   recovery   the released record's open turn is cut as after a v2 restart, and the queue is kept with its flags
//   shown      the first queued prompt (shown, another AI's) opens its turn and adds no UserPrompt item
//   not_shown  after its Done, the next (the person's, not shown) opens its turn and adds its one UserPrompt item
//
// Linked against nexus_app_drivers as shipped: the session is the admin seat's (the authority below says so), which
// may run a Mock driver. Mock processes only: no real time, sockets or network; the store is in memory.
#include "sessions.h"

#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <memory>
#include <string>
#include <vector>

namespace {

using namespace nexus::app::drivers;
namespace st = nexus::app::store;

int g_checks = 0;

[[noreturn]] void fail_at(const char* expr, int line) {
    std::fprintf(stderr, "CHECK FAILED at line %d: %s\n", line, expr);
    std::abort();
}

#define CHECK(x)                          \
    do {                                  \
        ++g_checks;                       \
        if (!(x)) fail_at(#x, __LINE__);  \
    } while (0)

Status pass_through_wall(const SessionConfig&, const HarnessLaunchOptions&, std::vector<std::string>&,
                         std::vector<int>&) {
    return Status::ok();
}

constexpr const char* kHeld = "Nexus message from birch (id nx-2-fedcba9876543210fedcba9876543210)\n\nThe gate";
constexpr const char* kPerson = "And the gate?";

std::size_t user_items(const SessionSnapshot& s, const std::string& text) {
    return static_cast<std::size_t>(std::count_if(s.transcript.begin(), s.transcript.end(), [&](const auto& it) {
        return it.kind == SessionSnapshot::TranscriptItem::Kind::UserPrompt && it.text == text;
    }));
}

// The record as the gate writes it: v1's open turn, and the queue with the held mail (shown) and the person's prompt.
SessionSnapshot released() {
    SessionSnapshot s;
    s.config.session_id = "7";
    s.config.ai_name = "alder";
    s.config.harness = Harness::Mock;
    s.config.binary = "/bin/mock";
    s.transcript.push_back(SessionSnapshot::TranscriptItem{SessionSnapshot::TranscriptItem::Kind::UserPrompt, 1,
                                                           kHeld, true});
    s.next_turn = 3;
    s.open_turn = 2;
    s.queue.push_back(SessionSnapshot::QueuedPrompt{kHeld, true, false, true});
    s.queue.push_back(SessionSnapshot::QueuedPrompt{kPerson, false, false, false});
    return s;
}

void test_record() {
    const SessionSnapshot s = released();
    const Bytes raw = encode_session_record(s);
    const std::string text(raw.begin(), raw.end());
    std::size_t shown_keys = 0;
    for (std::size_t at = text.find("\"shown\""); at != std::string::npos; at = text.find("\"shown\"", at + 1)) {
        ++shown_keys;
    }
    CHECK(shown_keys == 1);  // written only for the prompt that is shown
    SessionSnapshot back;
    CHECK(decode_session_record(st::ByteSpan(raw), back).is_ok());
    CHECK(back.queue.size() == 2 && back.queue[0].shown && !back.queue[1].shown);
    CHECK(back.queue[0].is_peer && !back.queue[1].is_peer);
    std::printf("  PASS test_record\n");
}

void test_release_drains() {
    st::MemFs mem;
    std::unique_ptr<st::Store> store;
    CHECK(st::Store::open(mem, "shown", st::OpenOptions{}, store).is_ok());
    CHECK(store
              ->transact([](st::Transaction& tx) {
                  return tx.put(std::string(DriverSessionManager::kSessionKind), "7",
                                encode_session_record(released()), st::SchemaVersion{1, 1, 1});
              })
              .is_ok());
    std::vector<std::string> writes;
    MockProcessHost host([&](std::string_view line) -> std::vector<std::string> {
        writes.emplace_back(line);
        return {};
    });
    std::unique_ptr<DriverSessionManager> mgr;
    CHECK(DriverSessionManager::open(*store, host, "guid-g", "/srv", mgr, {}, 1000).is_ok());
    mgr->set_wall_wrapper(pass_through_wall);
    mgr->set_admin_authority([](const std::string& ai) { return ai == "alder"; });
    const SessionSnapshot* s = mgr->session("7");
    CHECK(s != nullptr);

    // recovery: v1's turn is cut as after a v2 restart.
    CHECK(s->open_turn == 0 && !s->driver_down && s->return_owed >= 1);
    // The cut turn is told to go on, ahead of what v1 had waiting.
    CHECK(s->queue.size() == 3 && s->queue[0].is_wake && s->queue[1].shown && !s->queue[2].shown);
    CHECK(s->transcript.size() == 1);

    // shown: the held mail's turn opens with no second entry; its prompt goes to the driver (RETURNED went with the go on).
    CHECK(mgr->admin_start("7", true, 2000).is_ok());
    CHECK(s->open_turn == 3 && s->open_turn_is_wake && s->transcript.size() == 1);
    CHECK(writes.size() == 1 && writes[0].find("RETURNED:") != std::string::npos);
    writes.clear();
    {
        proto::Done dn;
        dn.turn = 3;
        host.enqueue_stdout_all(proto::encode_driver_message(dn));
    }
    CHECK(mgr->poll_session("7", 0, 2500).is_ok());
    CHECK(s->open_turn == 4);
    CHECK(s->open_turn_is_peer);
    CHECK(s->transcript.size() == 1 && user_items(*s, kHeld) == 1);
    CHECK(writes.size() == 1 && writes[0].find("The gate") != std::string::npos);
    CHECK(s->queue.size() == 1 && s->queue[0].text == kPerson);

    // not_shown: after its Done, the person's prompt opens the next turn and adds its one entry.
    {
        proto::Done dn;
        dn.turn = s->open_turn;
        dn.outcome = proto::Outcome::Ok;
        host.enqueue_stdout_all(proto::encode_driver_message(dn));
    }
    CHECK(mgr->poll_session("7", 0, 3000).is_ok());
    CHECK(s->open_turn == 5);
    CHECK(user_items(*s, kPerson) == 1 && user_items(*s, kHeld) == 1);
    CHECK(s->queue.empty());

    // The record the manager keeps says the same.
    st::Record rec;
    CHECK(store->get_into(std::string(DriverSessionManager::kSessionKind), "7", rec));
    SessionSnapshot stored;
    CHECK(decode_session_record(st::ByteSpan(rec.value), stored).is_ok());
    CHECK(stored.queue.empty() && user_items(stored, kHeld) == 1 && user_items(stored, kPerson) == 1);
    std::printf("  PASS test_release_drains\n");
}

}  // namespace

int main() {
    test_record();
    test_release_drains();
    std::printf("app_drivers_queued_shown: %d checks passed\n", g_checks);
    return 0;
}

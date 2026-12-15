// Standalone WindowShell::sync_from_engine stress & worst-state edge tests:
//   - growing_text shrinking / clearing
//   - empty transcript
//   - session removed from replicated store (and re-created with identical bytes)
#include "window_shell.h"

#include "prompt_outbox.h"
#include "session_cursor.h"
#include "store.h"
#include "sync.h"

#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <memory>
#include <string>

namespace {

namespace store_ns = nexus::app::store;
namespace sync_ns = nexus::app::sync;
namespace win_ns = nexus::app::window;

int g_checks = 0;

void fail_check(const char* expr, int line) {
    std::fprintf(stderr, "FAIL (%s:%d): %s\n", __FILE__, line, expr);
    std::exit(1);
}

#define CHECK(expr)                      \
    do {                                 \
        ++g_checks;                      \
        if (!(expr)) {                   \
            fail_check(#expr, __LINE__); \
        }                                \
    } while (0)

void pump(sync_ns::ServerSync& srv, sync_ns::WindowSync& win, int rounds = 8) {
    for (int i = 0; i < rounds; ++i) {
        CHECK(win.tick().is_ok());
        CHECK(srv.tick().is_ok());
        CHECK(win.tick().is_ok());
    }
}

void test_growing_text_shrink_clear_empty_and_session_removal() {
    store_ns::MemFs fs;
    std::unique_ptr<store_ns::Store> store;
    CHECK(store_ns::Store::open(fs, "win_stress", store_ns::OpenOptions{}, store).is_ok());

    sync_ns::MemoryChannelPair ch;
    sync_ns::ServerSync srv(*store, ch.server_side());
    CHECK(srv.start().is_ok());
    sync_ns::WindowSync win(ch.window_side());
    CHECK(win.send_hello().is_ok());
    pump(srv, win);

    win_ns::WindowShell shell;
    win_ns::TabState t{};
    t.tab_id = 1u;
    t.session_id = 5u;
    t.group = win_ns::TabGroup::Ai;
    t.title = "StressSession";
    CHECK(shell.open_tab(t).is_ok());
    const win_ns::AnimationPolicy anim{};

    // 1. Long growing_text
    sync_ns::SessionProjectionInput in{};
    in.session_id = 5u;
    in.open_turn_id = 1u;
    in.driver_alive = true;
    in.transcript_entries = {
        sync_ns::SyncedTranscriptEntry{0u, 1u, sync_ns::SyncedTranscriptKind::Person, true, false, "hi"},
    };
    in.growing_text = "This is a much longer streaming response that will shrink";
    CHECK(sync_ns::publish_session_projection(*store, in).is_ok());
    pump(srv, win);
    shell.sync_from_engine(win, sync_ns::LinkPhase::Connected, 5u, 0.016, anim);
    {
        const auto r = shell.find_transcript_for_session(5u)->rendered_entries();
        CHECK(r.size() == 2u);
        CHECK(r[1].text == "This is a much longer streaming response that will shrink");
        CHECK(shell.find_transcript_for_session(5u)->has_open_turn());
    }

    // 2. growing_text shrinks while turn still open
    in.growing_text = "Short";
    CHECK(sync_ns::publish_session_projection(*store, in).is_ok());
    pump(srv, win);
    shell.sync_from_engine(win, sync_ns::LinkPhase::Connected, 5u, 0.016, anim);
    {
        const auto r = shell.find_transcript_for_session(5u)->rendered_entries();
        CHECK(r.size() == 2u);
        CHECK(r[1].text == "Short");
        CHECK(shell.find_transcript_for_session(5u)->has_open_turn());
    }

    // 3. growing_text cleared while turn still open
    in.growing_text.clear();
    CHECK(sync_ns::publish_session_projection(*store, in).is_ok());
    pump(srv, win);
    shell.sync_from_engine(win, sync_ns::LinkPhase::Connected, 5u, 0.016, anim);
    {
        const auto r = shell.find_transcript_for_session(5u)->rendered_entries();
        CHECK(r.size() == 1u);
        CHECK(r[0].text == "hi");
        CHECK(shell.find_transcript_for_session(5u)->has_open_turn());
    }

    // 4. Empty transcript (no entries, no open turn)
    in.transcript_entries.clear();
    in.open_turn_id = 0u;
    CHECK(sync_ns::publish_session_projection(*store, in).is_ok());
    pump(srv, win);
    shell.sync_from_engine(win, sync_ns::LinkPhase::Connected, 5u, 0.016, anim);
    {
        const auto r = shell.find_transcript_for_session(5u)->rendered_entries();
        CHECK(r.empty());
        CHECK(!shell.find_transcript_for_session(5u)->has_open_turn());
    }

    // 5. Repopulate, then REMOVE both kKindSessionTranscript and kKindSessionStatus from store
    in.transcript_entries = {
        sync_ns::SyncedTranscriptEntry{0u, 2u, sync_ns::SyncedTranscriptKind::Person, true, false, "before-delete"},
    };
    CHECK(sync_ns::publish_session_projection(*store, in).is_ok());
    pump(srv, win);
    shell.sync_from_engine(win, sync_ns::LinkPhase::Connected, 5u, 0.016, anim);
    CHECK(shell.find_transcript_for_session(5u)->rendered_entries().size() == 1u);
    CHECK(shell.session_status_for(5u) != nullptr);

    CHECK(store->transact([](store_ns::Transaction& tx) -> store_ns::Status {
        store_ns::Status s1 = tx.erase(sync_ns::kKindSessionTranscript, "5");
        if (!s1.is_ok()) return s1;
        return tx.erase(sync_ns::kKindSessionStatus, "5");
    }).is_ok());
    pump(srv, win);
    shell.sync_from_engine(win, sync_ns::LinkPhase::Connected, 5u, 0.016, anim);
    CHECK(shell.session_status_for(5u) == nullptr);
    CHECK(shell.find_transcript_for_session(5u)->rendered_entries().empty());

    // 6. Re-creating session with the exact same bytes must re-sync cleanly (cache invalidated on removal).
    CHECK(sync_ns::publish_session_projection(*store, in).is_ok());
    pump(srv, win);
    shell.sync_from_engine(win, sync_ns::LinkPhase::Connected, 5u, 0.016, anim);
    CHECK(shell.session_status_for(5u) != nullptr);
    CHECK(shell.find_transcript_for_session(5u)->rendered_entries().size() == 1u);
    CHECK(shell.find_transcript_for_session(5u)->rendered_entries()[0].text == "before-delete");
}

}  // namespace

int main() {
    test_growing_text_shrink_clear_empty_and_session_removal();
    std::printf("app_window_sync_stress_test: PASS (%d checks)\n", g_checks);
    return 0;
}

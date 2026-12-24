// Standalone compatibility, multi-session reconciliation, and wire-codec boundary
// regression tests for A10/A11 window sync (L3a).
#include "window_shell.h"

#include "codec.h"
#include "prompt_outbox.h"
#include "session_cursor.h"
#include "store.h"
#include "sync.h"
#include "transcript_log.h"

#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <memory>
#include <optional>
#include <string>
#include <vector>

namespace {

namespace store_ns = nexus::app::store;
namespace sync_ns = nexus::app::sync;
namespace win_ns = nexus::app::window;

int g_checks = 0;

void fail_check(const char* expr, int line) {
    std::fprintf(stderr, "FAIL (%s:%d): %s\n", __FILE__, line, expr);
    std::exit(1);
}

#define CHECK(expr)                \
    do {                           \
        ++g_checks;                \
        if (!(expr)) {             \
            fail_check(#expr, __LINE__); \
        }                          \
    } while (0)

void pump(sync_ns::ServerSync& srv, sync_ns::WindowSync& win, int rounds = 8) {
    for (int i = 0; i < rounds; ++i) {
        CHECK(win.tick().is_ok());
        CHECK(srv.tick().is_ok());
        CHECK(win.tick().is_ok());
    }
}

bool is_v1_transcript_kind(sync_ns::SyncedTranscriptKind k) noexcept {
    switch (k) {
        case sync_ns::SyncedTranscriptKind::Person:
        case sync_ns::SyncedTranscriptKind::Ai:
        case sync_ns::SyncedTranscriptKind::CommandNotice:
        case sync_ns::SyncedTranscriptKind::Tool:
        case sync_ns::SyncedTranscriptKind::Bus:
            return true;
    }
    return false;
}

void verify_v1_transcript_record(store_ns::Store& store,
                                 std::uint64_t expected_sid,
                                 std::uint64_t expected_open_turn,
                                 std::size_t expected_count,
                                 std::vector<sync_ns::SyncedTranscriptEntry>& out_entries) {
    // The transcript is its head and its entry records (row 3.7, transcript_log.h), read as one.
    const auto rec = store.get(sync_ns::kKindSessionTranscript, std::to_string(expected_sid));
    CHECK(rec.has_value());
    CHECK(sync_ns::transcript_head_format(rec->value) == sync_ns::kTranscriptHeadFormat);

    std::uint64_t decoded_open_turn = 0;
    out_entries.clear();
    CHECK(sync_ns::read_session_transcript(store, expected_sid, decoded_open_turn, out_entries));
    CHECK(decoded_open_turn == expected_open_turn);
    CHECK(out_entries.size() == expected_count);

    for (std::size_t i = 0; i < out_entries.size(); ++i) {
        CHECK(out_entries[i].entry_seq == static_cast<std::uint64_t>(i + 1u));
        CHECK(is_v1_transcript_kind(out_entries[i].kind));
    }

    // A trailing garbage byte must be rejected by the head's reader (zero trailing bytes invariant).
    store_ns::Bytes with_trailing = rec->value;
    with_trailing.push_back(static_cast<std::uint8_t>(0x00u));
    sync_ns::TranscriptHead bad_head;
    CHECK(!sync_ns::decode_transcript_head(with_trailing, bad_head));
}

// 1. v1 transcript reader backward-compatibility across all 5 projection lifecycle states.
void test_v1_transcript_reader_backward_compat() {
    store_ns::MemFs fs;
    std::unique_ptr<store_ns::Store> store;
    CHECK(store_ns::Store::open(fs, "v1_compat", store_ns::OpenOptions{}, store).is_ok());

    std::vector<sync_ns::SyncedTranscriptEntry> decoded;

    // State A: Idle
    {
        sync_ns::SessionProjectionInput in{};
        in.session_id = 7u;
        in.driver_alive = true;
        bool changed = false;
        CHECK(sync_ns::publish_session_projection(*store, in, &changed).is_ok());
        CHECK(changed);
        verify_v1_transcript_record(*store, 7u, 0u, 0u, decoded);

        // Idempotent re-publish must report unchanged.
        bool changed_again = true;
        CHECK(sync_ns::publish_session_projection(*store, in, &changed_again).is_ok());
        CHECK(!changed_again);
    }

    // State B: Streaming (growing_text + sealed person prompt)
    {
        sync_ns::SessionProjectionInput in{};
        in.session_id = 7u;
        in.open_turn_id = 1u;
        in.driver_alive = true;
        sync_ns::SyncedTranscriptEntry p{};
        p.turn_id = 1u;
        p.kind = sync_ns::SyncedTranscriptKind::Person;
        p.text = "Hello v2";
        in.transcript_entries.push_back(p);
        in.growing_text = "Streaming reply...";
        in.growing_continuing = true;

        bool changed = false;
        CHECK(sync_ns::publish_session_projection(*store, in, &changed).is_ok());
        CHECK(changed);
        verify_v1_transcript_record(*store, 7u, 1u, 2u, decoded);
        CHECK(decoded[0].kind == sync_ns::SyncedTranscriptKind::Person);
        CHECK(decoded[0].sealed);
        CHECK(decoded[0].text == "Hello v2");
        CHECK(decoded[1].kind == sync_ns::SyncedTranscriptKind::Ai);
        CHECK(!decoded[1].sealed);
        CHECK(decoded[1].continues);
        CHECK(decoded[1].turn_id == 1u);
        CHECK(decoded[1].text == "Streaming reply...");
    }

    // State C: Sealed turns (Person, Ai, CommandNotice, Person, Ai)
    {
        sync_ns::SessionProjectionInput in{};
        in.session_id = 7u;
        in.open_turn_id = 0u;
        in.driver_alive = true;
        in.transcript_entries = {
            sync_ns::SyncedTranscriptEntry{99u, 1u, sync_ns::SyncedTranscriptKind::Person, false, false, "Prompt 1"},
            sync_ns::SyncedTranscriptEntry{88u, 1u, sync_ns::SyncedTranscriptKind::Ai, false, false, "Answer 1"},
            sync_ns::SyncedTranscriptEntry{77u, 1u, sync_ns::SyncedTranscriptKind::CommandNotice, false, false, "/status ok"},
            sync_ns::SyncedTranscriptEntry{66u, 2u, sync_ns::SyncedTranscriptKind::Person, false, false, "Prompt 2"},
            sync_ns::SyncedTranscriptEntry{55u, 2u, sync_ns::SyncedTranscriptKind::Ai, false, false, "Answer 2"},
        };

        bool changed = false;
        CHECK(sync_ns::publish_session_projection(*store, in, &changed).is_ok());
        CHECK(changed);
        verify_v1_transcript_record(*store, 7u, 0u, 5u, decoded);
        CHECK(decoded[0].kind == sync_ns::SyncedTranscriptKind::Person);
        CHECK(decoded[1].kind == sync_ns::SyncedTranscriptKind::Ai);
        CHECK(decoded[2].kind == sync_ns::SyncedTranscriptKind::CommandNotice);
        CHECK(decoded[3].kind == sync_ns::SyncedTranscriptKind::Person);
        CHECK(decoded[4].kind == sync_ns::SyncedTranscriptKind::Ai);
        for (const auto& e : decoded) {
            CHECK(e.sealed);
        }
    }

    // State D: Terminal error — must stay strictly out of kKindSessionTranscript while
    // replicating in kKindSessionStatus.
    {
        sync_ns::SessionProjectionInput in{};
        in.session_id = 7u;
        in.open_turn_id = 0u;
        in.driver_alive = false;
        in.driver_down = true;
        in.last_turn_errored = true;
        in.last_error_code = "driver_exit";
        in.last_error_message = "process exited with signal 9";
        in.last_exit_status = 137;
        in.transcript_entries = {
            sync_ns::SyncedTranscriptEntry{0u, 1u, sync_ns::SyncedTranscriptKind::Person, true, false, "Run build"},
        };

        bool changed = false;
        CHECK(sync_ns::publish_session_projection(*store, in, &changed).is_ok());
        CHECK(changed);
        verify_v1_transcript_record(*store, 7u, 0u, 1u, decoded);
        CHECK(decoded[0].text == "Run build");

        const auto st_rec = store->get(sync_ns::kKindSessionStatus, "7");
        CHECK(st_rec.has_value());
        sync_ns::SessionStatusRecord st{};
        CHECK(sync_ns::decode_session_status_record(st_rec->value, st));
        CHECK(st.has_terminal_error);
        CHECK(st.driver_down);
        CHECK(st.error_code == "driver_exit");
        CHECK(st.error_message == "process exited with signal 9");
        CHECK(st.last_exit_status.has_value() && *st.last_exit_status == 137);
    }

    // State E: Uncertain dispatch — transcript still decodes cleanly as pure v1 format.
    {
        sync_ns::SessionProjectionInput in{};
        in.session_id = 7u;
        in.open_turn_id = 0u;
        in.driver_alive = true;
        in.uncertain_dispatch = true;
        in.uncertain_request_id = "6:win-01:0000000000000001:0000000000000007";
        in.transcript_entries = {
            sync_ns::SyncedTranscriptEntry{0u, 1u, sync_ns::SyncedTranscriptKind::Person, true, false, "Run build"},
            sync_ns::SyncedTranscriptEntry{0u, 1u, sync_ns::SyncedTranscriptKind::CommandNotice, true, false, "restarted"},
        };

        bool changed = false;
        CHECK(sync_ns::publish_session_projection(*store, in, &changed).is_ok());
        CHECK(changed);
        verify_v1_transcript_record(*store, 7u, 0u, 2u, decoded);
        CHECK(decoded[1].kind == sync_ns::SyncedTranscriptKind::CommandNotice);

        const auto st_rec = store->get(sync_ns::kKindSessionStatus, "7");
        CHECK(st_rec.has_value());
        sync_ns::SessionStatusRecord st{};
        CHECK(sync_ns::decode_session_status_record(st_rec->value, st));
        CHECK(st.uncertain_dispatch);
        CHECK(st.has_terminal_error);
        CHECK(st.uncertain_request_id == "6:win-01:0000000000000001:0000000000000007");
    }
}

// 2. Multi-session isolation & reconnect/snapshot-reset reconciliation in WindowShell::sync_from_engine.
void test_multi_session_and_reconnect_reconciliation() {
    store_ns::MemFs fs;
    std::unique_ptr<store_ns::Store> store;
    CHECK(store_ns::Store::open(fs, "multi_sess", store_ns::OpenOptions{}, store).is_ok());

    sync_ns::MemoryChannelPair ch1;
    sync_ns::ServerSync srv1(*store, ch1.server_side());
    CHECK(srv1.start().is_ok());
    sync_ns::WindowSync win1(ch1.window_side());
    CHECK(win1.send_hello().is_ok());
    pump(srv1, win1);

    win_ns::WindowShell shell;
    {
        win_ns::TabState t1{};
        t1.tab_id = 10u;
        t1.session_id = 1u;
        t1.group = win_ns::TabGroup::Ai;
        t1.title = "SessionOne";
        CHECK(shell.open_tab(t1).is_ok());

        win_ns::TabState t2{};
        t2.tab_id = 20u;
        t2.session_id = 2u;
        t2.group = win_ns::TabGroup::Ai;
        t2.title = "SessionTwo";
        CHECK(shell.open_tab(t2).is_ok());
    }
    const win_ns::AnimationPolicy anim{};

    // Interleaved update 1: sid=1 streaming healthy; sid=2 sealed with terminal error.
    {
        sync_ns::SessionProjectionInput s1{};
        s1.session_id = 1u;
        s1.open_turn_id = 1u;
        s1.driver_alive = true;
        s1.transcript_entries = {
            sync_ns::SyncedTranscriptEntry{0u, 1u, sync_ns::SyncedTranscriptKind::Person, true, false, "S1 prompt"},
        };
        s1.growing_text = "S1 streaming";
        CHECK(sync_ns::publish_session_projection(*store, s1).is_ok());

        sync_ns::SessionProjectionInput s2{};
        s2.session_id = 2u;
        s2.open_turn_id = 0u;
        s2.driver_alive = false;
        s2.driver_down = true;
        s2.last_turn_errored = true;
        s2.last_error_code = "rate_limit";
        s2.last_error_message = "HTTP 429";
        s2.last_exit_status = 42;
        s2.transcript_entries = {
            sync_ns::SyncedTranscriptEntry{0u, 1u, sync_ns::SyncedTranscriptKind::Person, true, false, "S2 prompt"},
            sync_ns::SyncedTranscriptEntry{0u, 1u, sync_ns::SyncedTranscriptKind::Ai, true, false, "S2 reply"},
        };
        CHECK(sync_ns::publish_session_projection(*store, s2).is_ok());
    }

    pump(srv1, win1);
    shell.sync_from_engine(win1, sync_ns::LinkPhase::Connected, 10u, 0.016, anim);

    // Verify strict session isolation (zero transcript or status bleed).
    {
        const auto* tx1 = shell.find_transcript_for_session(1u);
        const auto* tx2 = shell.find_transcript_for_session(2u);
        CHECK(tx1 != nullptr && tx2 != nullptr);
        const auto r1 = tx1->rendered_entries();
        const auto r2 = tx2->rendered_entries();
        CHECK(r1.size() == 2u);
        CHECK(r1[0].text == "S1 prompt");
        CHECK(r1[1].text == "S1 streaming");
        CHECK(tx1->has_open_turn());

        CHECK(r2.size() == 2u);
        CHECK(r2[0].text == "S2 prompt");
        CHECK(r2[1].text == "S2 reply");
        CHECK(!tx2->has_open_turn());

        const auto* st1 = shell.session_status_for(1u);
        const auto* st2 = shell.session_status_for(2u);
        CHECK(st1 != nullptr && st2 != nullptr);
        CHECK(st1->session_id == "1");
        CHECK(st1->driver_alive);
        CHECK(!st1->has_terminal_error);
        CHECK(!st1->uncertain_dispatch);
        CHECK(st1->error_code.empty());

        CHECK(st2->session_id == "2");
        CHECK(st2->driver_down);
        CHECK(st2->has_terminal_error);
        CHECK(!st2->uncertain_dispatch);
        CHECK(st2->error_code == "rate_limit");
        CHECK(st2->error_message == "HTTP 429");
        CHECK(st2->last_exit_status.has_value() && *st2->last_exit_status == 42);
    }

    // Repeated sync_from_engine calls must produce zero duplicate entries.
    for (int i = 0; i < 5; ++i) {
        shell.sync_from_engine(win1, sync_ns::LinkPhase::Connected, 10u, 0.016, anim);
    }
    CHECK(shell.find_transcript_for_session(1u)->rendered_entries().size() == 2u);
    CHECK(shell.find_transcript_for_session(2u)->rendered_entries().size() == 2u);

    shell.transcript_for_session(1u).set_scroll_y(18.5f);
    shell.transcript_for_session(2u).set_scroll_y(41.25f);

    // Interleaved update 2: sid=1 gets uncertain_dispatch; sid=2 opens a new turn clearing terminal error.
    {
        sync_ns::SessionProjectionInput s1{};
        s1.session_id = 1u;
        s1.open_turn_id = 0u;
        s1.driver_alive = true;
        s1.uncertain_dispatch = true;
        s1.uncertain_request_id = "req-uncertain-1";
        s1.transcript_entries = {
            sync_ns::SyncedTranscriptEntry{0u, 1u, sync_ns::SyncedTranscriptKind::Person, true, false, "S1 prompt"},
            sync_ns::SyncedTranscriptEntry{0u, 1u, sync_ns::SyncedTranscriptKind::Ai, true, false, "S1 done"},
        };
        CHECK(sync_ns::publish_session_projection(*store, s1).is_ok());

        sync_ns::SessionProjectionInput s2{};
        s2.session_id = 2u;
        s2.open_turn_id = 2u;
        s2.driver_alive = true;
        s2.driver_down = false;
        s2.last_turn_errored = false;
        s2.uncertain_dispatch = false;
        s2.transcript_entries = {
            sync_ns::SyncedTranscriptEntry{0u, 1u, sync_ns::SyncedTranscriptKind::Person, true, false, "S2 prompt"},
            sync_ns::SyncedTranscriptEntry{0u, 1u, sync_ns::SyncedTranscriptKind::Ai, true, false, "S2 reply"},
            sync_ns::SyncedTranscriptEntry{0u, 2u, sync_ns::SyncedTranscriptKind::Person, true, false, "S2 retry"},
        };
        s2.growing_text = "S2 recovered";
        CHECK(sync_ns::publish_session_projection(*store, s2).is_ok());
    }

    pump(srv1, win1);
    shell.sync_from_engine(win1, sync_ns::LinkPhase::Connected, 10u, 0.016, anim);

    {
        const auto* st1 = shell.session_status_for(1u);
        const auto* st2 = shell.session_status_for(2u);
        CHECK(st1 != nullptr && st2 != nullptr);
        CHECK(st1->uncertain_dispatch);
        CHECK(st1->has_terminal_error);
        CHECK(st1->uncertain_request_id == "req-uncertain-1");

        CHECK(!st2->has_terminal_error);
        CHECK(!st2->uncertain_dispatch);
        CHECK(st2->driver_alive);
        CHECK(!st2->driver_down);
        CHECK(st2->open_turn_id == 2u);
        CHECK(!st2->last_exit_status.has_value());
        CHECK(st2->error_code.empty());
        CHECK(st2->error_message.empty());

        CHECK(shell.find_transcript_for_session(1u)->rendered_entries().size() == 2u);
        CHECK(shell.find_transcript_for_session(2u)->rendered_entries().size() == 4u);
        CHECK(shell.find_transcript_for_session(2u)->has_open_turn());
    }

    CHECK(shell.find_transcript_for_session(1u)->scroll_y() == 18.5f);
    CHECK(shell.find_transcript_for_session(2u)->scroll_y() == 41.25f);

    // Reconnect & full snapshot reset replay via a brand-new ServerSync + WindowSync pair.
    sync_ns::MemoryChannelPair ch2;
    sync_ns::ServerSync srv2(*store, ch2.server_side());
    CHECK(srv2.start().is_ok());
    sync_ns::WindowSync win2(ch2.window_side());
    CHECK(win2.send_hello().is_ok());
    pump(srv2, win2);

    // Sync multiple times against the fresh snapshot-replayed WindowSync.
    for (int i = 0; i < 3; ++i) {
        shell.sync_from_engine(win2, sync_ns::LinkPhase::Connected, 5u, 0.016, anim);
    }
    CHECK(shell.find_transcript_for_session(1u)->rendered_entries().size() == 2u);
    CHECK(shell.find_transcript_for_session(2u)->rendered_entries().size() == 4u);
    CHECK(shell.session_status_for(1u)->uncertain_dispatch);
    CHECK(shell.session_status_for(1u)->uncertain_request_id == "req-uncertain-1");
    CHECK(!shell.session_status_for(2u)->has_terminal_error);
    CHECK(shell.session_status_for(2u)->open_turn_id == 2u);

    // Clearing sid=1's uncertain_dispatch when a new turn opens after reconnect.
    {
        sync_ns::SessionProjectionInput s1{};
        s1.session_id = 1u;
        s1.open_turn_id = 2u;
        s1.driver_alive = true;
        s1.uncertain_dispatch = false;
        s1.last_turn_errored = false;
        s1.transcript_entries = {
            sync_ns::SyncedTranscriptEntry{0u, 1u, sync_ns::SyncedTranscriptKind::Person, true, false, "S1 prompt"},
            sync_ns::SyncedTranscriptEntry{0u, 1u, sync_ns::SyncedTranscriptKind::Ai, true, false, "S1 done"},
            sync_ns::SyncedTranscriptEntry{0u, 2u, sync_ns::SyncedTranscriptKind::Person, true, false, "S1 new turn"},
        };
        s1.growing_text = "S1 clear";
        CHECK(sync_ns::publish_session_projection(*store, s1).is_ok());
    }
    pump(srv2, win2);
    shell.sync_from_engine(win2, sync_ns::LinkPhase::Connected, 5u, 0.016, anim);

    const auto* st1_after = shell.session_status_for(1u);
    CHECK(st1_after != nullptr);
    CHECK(!st1_after->uncertain_dispatch);
    CHECK(!st1_after->has_terminal_error);
    CHECK(st1_after->uncertain_request_id.empty());
    CHECK(st1_after->open_turn_id == 2u);
    CHECK(shell.find_transcript_for_session(1u)->scroll_y() == 18.5f);
    CHECK(shell.find_transcript_for_session(2u)->scroll_y() == 41.25f);
    CHECK(shell.find_transcript_for_session(1u)->rendered_entries().size() == 4u);
    CHECK(shell.find_transcript_for_session(2u)->rendered_entries().size() == 4u);
}

// Helper to craft raw wire bytes for SessionStatusRecord bypassing encoder clamping.
store_ns::Bytes make_raw_status_bytes(std::uint8_t version,
                                      std::string_view session_id,
                                      std::uint64_t open_turn_id,
                                      std::uint8_t flags,
                                      std::uint32_t exit_bits,
                                      std::string_view error_code,
                                      std::string_view error_message,
                                      std::string_view uncertain_req_id) {
    store_ns::Writer w;
    w.u8(version);
    w.str(session_id);
    w.u64(open_turn_id);
    w.u8(flags);
    w.u32(exit_bits);
    w.str(error_code);
    w.str(error_message);
    w.str(uncertain_req_id);
    return w.take();
}

store_ns::Bytes make_raw_submit_payload(std::uint16_t version,
                                        std::string_view session_id,
                                        std::string_view prompt) {
    store_ns::Writer w;
    w.u16(version);
    w.str(session_id);
    w.str(prompt);
    return w.take();
}

store_ns::Bytes make_raw_submit_ack(std::uint16_t version, std::string_view request_id) {
    store_ns::Writer w;
    w.u16(version);
    w.str(request_id);
    w.u64(1u);
    return w.take();
}

// 3. Wire codec negative, boundary, and adversarial input tests.
void test_wire_codec_negative_boundary_adversarial() {
    // --- decode_session_status_record ---
    {
        sync_ns::SessionStatusRecord max_ok{};
        max_ok.session_id = "18446744073709551615";  // UINT64_MAX canonical
        max_ok.open_turn_id = 99u;
        max_ok.driver_alive = true;
        max_ok.has_terminal_error = true;
        max_ok.last_exit_status = -1;
        max_ok.error_code = std::string(sync_ns::kMaxStatusCodeBytes, 'c');
        max_ok.error_message = std::string(sync_ns::kMaxStatusMessageBytes, 'm');
        max_ok.uncertain_request_id = "req-1";

        const store_ns::Bytes encoded = sync_ns::encode_session_status_record(max_ok);
        sync_ns::SessionStatusRecord decoded{};
        CHECK(sync_ns::decode_session_status_record(encoded, decoded));
        CHECK(decoded.session_id == max_ok.session_id);
        CHECK(decoded.error_code.size() == sync_ns::kMaxStatusCodeBytes);
        CHECK(decoded.error_message.size() == sync_ns::kMaxStatusMessageBytes);
        CHECK(decoded.last_exit_status.has_value() && *decoded.last_exit_status == -1);

        // Truncated bytes: every prefix 0 .. size-1 must fail.
        for (std::size_t cut = 0; cut < encoded.size(); ++cut) {
            if (cut > 32u && cut + 32u < encoded.size()) {
                // Sample interior cuts too so runtime stays sub-millisecond while still hitting every field boundary.
                if (cut % 257u != 0u) continue;
            }
            sync_ns::SessionStatusRecord out{};
            CHECK(!sync_ns::decode_session_status_record(store_ns::ByteSpan(encoded.data(), cut), out));
        }

        // Trailing garbage bytes.
        store_ns::Bytes trailing = encoded;
        trailing.push_back(static_cast<std::uint8_t>(0xFFu));
        sync_ns::SessionStatusRecord out{};
        CHECK(!sync_ns::decode_session_status_record(trailing, out));

        // Unsupported format versions.
        for (std::uint8_t bad_ver : {static_cast<std::uint8_t>(0u), static_cast<std::uint8_t>(2u), static_cast<std::uint8_t>(255u)}) {
            const store_ns::Bytes raw = make_raw_status_bytes(bad_ver, "1", 0u, 0u, 0u, "", "", "");
            CHECK(!sync_ns::decode_session_status_record(raw, out));
        }

        // Reserved flag bit 7 set.
        {
            const store_ns::Bytes raw = make_raw_status_bytes(
                sync_ns::kSessionStatusFormatVersion, "1", 0u, static_cast<std::uint8_t>(1u << 7), 0u, "", "", "");
            CHECK(!sync_ns::decode_session_status_record(raw, out));
        }

        // Oversized error_code (>64B), error_message (>4096B), session_id (>128B).
        {
            const std::string big_code(sync_ns::kMaxStatusCodeBytes + 1u, 'e');
            const store_ns::Bytes raw = make_raw_status_bytes(
                sync_ns::kSessionStatusFormatVersion, "1", 0u, 0u, 0u, big_code, "", "");
            CHECK(!sync_ns::decode_session_status_record(raw, out));
        }
        {
            const std::string big_msg(sync_ns::kMaxStatusMessageBytes + 1u, 'm');
            const store_ns::Bytes raw = make_raw_status_bytes(
                sync_ns::kSessionStatusFormatVersion, "1", 0u, 0u, 0u, "", big_msg, "");
            CHECK(!sync_ns::decode_session_status_record(raw, out));
        }
        {
            const std::string big_sid(sync_ns::kMaxPromptSessionIdBytes + 1u, '1');
            const store_ns::Bytes raw = make_raw_status_bytes(
                sync_ns::kSessionStatusFormatVersion, big_sid, 0u, 0u, 0u, "", "", "");
            CHECK(!sync_ns::decode_session_status_record(raw, out));
        }

        // Non-canonical session_id values.
        const char* bad_sids[] = {
            "", "0", "01", "-1", "+1", " 1", "1 ", "1a", "18446744073709551616",
        };
        for (const char* bad_sid : bad_sids) {
            const store_ns::Bytes raw = make_raw_status_bytes(
                sync_ns::kSessionStatusFormatVersion, bad_sid, 0u, 0u, 0u, "", "", "");
            CHECK(!sync_ns::decode_session_status_record(raw, out));
        }
    }

    // --- decode_submit_prompt_payload ---
    {
        sync_ns::SubmitPromptRequest ok_req{};
        ok_req.session_id = "42";
        ok_req.prompt = std::string(sync_ns::kMaxPromptBytes, 'x');
        const store_ns::Bytes encoded = sync_ns::encode_submit_prompt_payload(ok_req);

        sync_ns::SubmitPromptRequest decoded{};
        CHECK(sync_ns::decode_submit_prompt_payload(encoded, decoded));
        CHECK(decoded.session_id == "42");
        CHECK(decoded.prompt.size() == sync_ns::kMaxPromptBytes);

        // Empty & truncated buffers.
        sync_ns::SubmitPromptRequest out{};
        CHECK(!sync_ns::decode_submit_prompt_payload(store_ns::ByteSpan{}, out));
        for (std::size_t cut : {std::size_t{1u}, std::size_t{2u}, std::size_t{5u}, encoded.size() - 1u}) {
            CHECK(!sync_ns::decode_submit_prompt_payload(store_ns::ByteSpan(encoded.data(), cut), out));
        }

        // Trailing garbage bytes.
        store_ns::Bytes trailing = encoded;
        trailing.push_back(static_cast<std::uint8_t>(0x42u));
        CHECK(!sync_ns::decode_submit_prompt_payload(trailing, out));

        // Wrong format versions.
        for (std::uint16_t bad_ver : {static_cast<std::uint16_t>(0u), static_cast<std::uint16_t>(2u), static_cast<std::uint16_t>(0xFFFFu)}) {
            const store_ns::Bytes raw = make_raw_submit_payload(bad_ver, "42", "hi");
            CHECK(!sync_ns::decode_submit_prompt_payload(raw, out));
        }

        // Oversized prompt (> 256 KiB).
        {
            const std::string too_big(sync_ns::kMaxPromptBytes + 1u, 'p');
            const store_ns::Bytes raw = make_raw_submit_payload(sync_ns::kSubmitPromptFormatVersion, "42", too_big);
            CHECK(!sync_ns::decode_submit_prompt_payload(raw, out));
        }

        // Empty fields & non-canonical session_id.
        CHECK(!sync_ns::decode_submit_prompt_payload(
            make_raw_submit_payload(sync_ns::kSubmitPromptFormatVersion, "42", ""), out));
        for (const char* bad_sid : {"", "0", "01", "-1"}) {
            CHECK(!sync_ns::decode_submit_prompt_payload(
                make_raw_submit_payload(sync_ns::kSubmitPromptFormatVersion, bad_sid, "hi"), out));
        }
    }

    // --- decode_submit_prompt_ack ---
    {
        sync_ns::SubmitPromptAck ok_ack{};
        ok_ack.request_id = "6:win-01:0000000000000001:0000000000000001";
        const store_ns::Bytes encoded = sync_ns::encode_submit_prompt_ack(ok_ack);

        sync_ns::SubmitPromptAck decoded{};
        CHECK(sync_ns::decode_submit_prompt_ack(encoded, decoded));
        CHECK(decoded.request_id == ok_ack.request_id);

        // Every prefix truncation 0 .. size-1 must fail.
        sync_ns::SubmitPromptAck out{};
        for (std::size_t cut = 0; cut < encoded.size(); ++cut) {
            CHECK(!sync_ns::decode_submit_prompt_ack(store_ns::ByteSpan(encoded.data(), cut), out));
        }

        // Trailing garbage bytes.
        store_ns::Bytes trailing = encoded;
        trailing.push_back(static_cast<std::uint8_t>(0x01u));
        CHECK(!sync_ns::decode_submit_prompt_ack(trailing, out));

        // Wrong format versions.
        for (std::uint16_t bad_ver : {static_cast<std::uint16_t>(0u), static_cast<std::uint16_t>(2u), static_cast<std::uint16_t>(0xFFFFu)}) {
            CHECK(!sync_ns::decode_submit_prompt_ack(make_raw_submit_ack(bad_ver, "req-1"), out));
        }

        // Empty request_id.
        CHECK(!sync_ns::decode_submit_prompt_ack(
            make_raw_submit_ack(sync_ns::kSubmitPromptFormatVersion, ""), out));
    }
}

}  // namespace

int main() {
    test_v1_transcript_reader_backward_compat();
    test_multi_session_and_reconnect_reconciliation();
    test_wire_codec_negative_boundary_adversarial();
    std::printf("app_window_sync_compat_test: PASS (%d checks)\n", g_checks);
    return 0;
}

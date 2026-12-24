#include "desktop_test_harness.h"

#include <cstddef>
#include <cstdint>
#include <iostream>
#include <stdexcept>
#include <string>
#include <string_view>
#include <vector>

namespace {

using namespace nexus::app;
namespace ci = nexus::core::interface;
namespace test = nexus::app::test;

constexpr char kSecretName[] = "STEER_TOKEN";
constexpr char kDummySecret[] = "DUMMY_STEER_SECRET_888777666555";
constexpr char kRedactedTag[] = "<STEER_TOKEN>";

constexpr char kPrompt1[] = "Turn 1 from window-a: stream output while beta steers mid-turn.";
constexpr char kPeerSubject[] = "two-windows-steer-redaction";
constexpr char kPeerBody[] = "beta-steer-check-two-windows-redaction";
constexpr char kPrompt2[] = "Turn 2 from window-b: confirm follow-up reply also redacts secret.";

sync::ServerOptions make_server_options() {
    sync::ServerOptions options;
    options.expose_kind = [](std::string_view kind) {
        return kind == "roster" || kind == sync::kKindSessionCursor ||
               kind == sync::kKindSessionStatus || kind == sync::kKindSessionTranscript ||
               kind == sync::kKindSessionPromptQueue || kind == sync::kKindSessionName;
    };
    return options;
}

std::size_t count_pending_outbox_rows(store::Store& st) {
    auto tx = st.begin();
    test::require(tx != nullptr, "begin on store succeeded");
    std::size_t count = 0;
    for (const auto& rec : tx->list(sync::kKindPromptOutbox)) {
        if (rec.key.rfind("__meta/", 0) != 0) ++count;
    }
    return count;
}

sync::ServerSync::CommandHandler make_submit_handler() {
    return sync::make_submit_prompt_command_handler(
        [](const sync::SyncCommand&, const sync::SubmitPromptRequest& req, store::Transaction& tx) {
            if (!tx.get(drivers::DriverSessionManager::kSessionKind, req.session_id)) {
                return sync::Status::make(sync::Code::NotFound, "unknown session");
            }
            return sync::Status::ok();
        });
}

struct TranscriptSnapshot {
    window::TranscriptEntryKind kind;
    bool closed = false;
    std::string text;
};

std::vector<TranscriptSnapshot> snapshot_transcript(const window::SessionTranscript* tx) {
    test::require(tx != nullptr && tx->streaming_text().empty(), "settled transcript exists");
    std::vector<TranscriptSnapshot> out;
    out.reserve(tx->committed_entries().size());
    for (const auto& entry : tx->committed_entries()) {
        out.push_back(TranscriptSnapshot{entry.kind, entry.closed, entry.text});
    }
    return out;
}

bool transcripts_equal(const std::vector<TranscriptSnapshot>& a, const std::vector<TranscriptSnapshot>& b) {
    if (a.size() != b.size()) return false;
    for (std::size_t i = 0; i < a.size(); ++i) {
        if (a[i].kind != b[i].kind || a[i].closed != b[i].closed || a[i].text != b[i].text) {
            return false;
        }
    }
    return true;
}

class WindowPeer {
public:
    explicit WindowPeer(const engine::EngineConfig& config) : window_(config) {}

    template <class Channel>
    void open(Channel& channel) {
        test::require(window_.open(&channel).ok(), "open UnifiedWindowEngine peer");
    }

    bool ready() {
        return window_.window_sync() && window_.window_sync()->ready();
    }

    void render_frame() {
        test::require(window_.render_surface_rgba("scripts/sprint/dashboard.star", "build_sprint_dashboard",
                                                  "", ++frame_, 640, 360, rgba_, 1.0f, nullptr, true).ok(),
                      "render window peer RGBA frame");
    }

    void verify_render_clean_no_secret(std::string_view secret, const char* label) {
        const auto frame = window_.shell().render_active_frame(++frame_, window_.window_sync());
        test::require(!frame.arena_overflow && !frame.locked && !frame.content_blanked &&
                          frame.node_count > 0u && frame.cmd_count > 0u,
                      label);
        for (std::size_t i = 0; i < frame.cmd_count; ++i) {
            if (!frame.cmds[i].text.empty()) {
                test::require(frame.cmds[i].text.find(secret) == std::string_view::npos, label);
            }
        }
    }

    window::TabState tab(std::string_view title) const {
        for (const auto& t : window_.shell().tab_strip().tabs()) {
            if (t.group == window::TabGroup::Ai && t.title == title) return t;
        }
        throw std::runtime_error("configured AI tab did not appear: " + std::string(title));
    }

    template <class PumpFn>
    void select(const window::TabState& t, PumpFn&& pump_all) {
        test::require(window_.shell().select_tab(t.tab_id, 0).is_ok(), "select AI tab on window peer");
        pump_all();
        test::require(window_.shell().focused_composer_session() == t.session_id,
                      "selected AI tab composer owns focus on window peer");
    }

    template <class PumpFn>
    void type_and_submit(const window::TabState& t, std::string_view prompt, PumpFn&& pump_all) {
        ci::Input text;
        text.kind = ci::InputKind::text;
        text.text = std::string(prompt);
        window_.route_input(text);
        test::require(window_.shell().draft_for_session(t.session_id).text == prompt,
                      "typed text reached window peer draft");
        ci::Input enter;
        enter.kind = ci::InputKind::key_down;
        enter.key_sym = 13u;
        nexus::app::test::send_with_enter(window_, enter);
        pump_all();
        test::require(window_.shell().draft_for_session(t.session_id).text.empty(),
                      "accepted command cleared draft on window peer");
    }

    const window::SessionTranscript* transcript(std::uint64_t sid) const {
        return window_.shell().find_transcript_for_session(sid);
    }

    sync::CursorLook cursor_look(std::uint64_t sid) {
        return window_.shell().cursor_for_session(sid).state().look;
    }

    sync::WindowSync* window_sync() { return window_.window_sync(); }

private:
    engine::UnifiedWindowEngine window_;
    std::uint64_t frame_ = 0;
    std::vector<std::uint8_t> rgba_;
};

void require_no_raw_secret_anywhere(engine::UnifiedServerEngine& server,
                                    WindowPeer& win_a,
                                    WindowPeer& win_b,
                                    std::uint64_t sid,
                                    const char* context) {
    win_a.verify_render_clean_no_secret(kDummySecret, context);
    win_b.verify_render_clean_no_secret(kDummySecret, context);

    const std::string key = std::to_string(sid);
    for (WindowPeer* w : {&win_a, &win_b}) {
        if (const auto* view = w->transcript(sid)) {
            test::require(view->streaming_text().find(kDummySecret) == std::string::npos, context);
            for (const auto& entry : view->committed_entries()) {
                test::require(entry.text.find(kDummySecret) == std::string::npos, context);
            }
        }
        if (const auto* ws = w->window_sync()) {
            if (const auto wraw = ws->get(sync::kKindSessionTranscript, key); wraw.has_value()) {
                const std::string bytes(reinterpret_cast<const char*>(wraw->value.data()),
                                        wraw->value.size());
                test::require(bytes.find(kDummySecret) == std::string::npos, context);
            }
        }
    }
    if (const auto raw = server.store().get(sync::kKindSessionTranscript, key); raw.has_value()) {
        const std::string bytes(reinterpret_cast<const char*>(raw->value.data()), raw->value.size());
        test::require(bytes.find(kDummySecret) == std::string::npos, context);
    }
    if (const auto drec = server.store().get(drivers::DriverSessionManager::kSessionKind, key);
        drec.has_value()) {
        const std::string bytes(reinterpret_cast<const char*>(drec->value.data()), drec->value.size());
        test::require(bytes.find(kDummySecret) == std::string::npos, context);
    }
    if (const auto* drv = server.drivers().session(key)) {
        test::require(drv->growing_text.find(kDummySecret) == std::string::npos, context);
        for (const auto& entry : drv->transcript) {
            test::require(entry.text.find(kDummySecret) == std::string::npos, context);
        }
    }
}

void test_desktop_two_windows_steer_redaction(const char* repo_root) {
    test::Scratch state("nexus-two-windows-steer-redaction");
    (void)test::write_roster_fixtures(
        state.path,
        R"({"version":2,"ais":[
            {"name":"alpha","accounts":["fixture"],"admin":true},
            {"name":"beta","accounts":["fixture"],"admin":true}
        ]})");

    unsigned turn1_sends = 0;
    unsigned turn2_sends = 0;
    unsigned alpha_peer_steers = 0;
    std::string peer_steer_uuid;

    test::PerSessionMockHost host([&](const std::string& seat, std::string_view line) -> std::vector<std::string> {
        if (seat != "alpha") return {};
        if (line.find(kPrompt1) != std::string_view::npos) {
            ++turn1_sends;
            return {
                R"({"type":"stream_event","parent_tool_use_id":null,"event":{"type":"message_start","message":{"id":"2wsr-t1"}}})",
                test::make_text_delta("Pre-steer token=DUMMY_STEER_"),
            };
        }
        if (line.find(kPeerBody) != std::string_view::npos) {
            ++alpha_peer_steers;
            const auto pos = line.find(R"("uuid":")");
            if (pos != std::string_view::npos) {
                const auto start = pos + 8;
                const auto end = line.find('"', start);
                if (end != std::string_view::npos) {
                    peer_steer_uuid.assign(line.substr(start, end - start));
                }
            }
            return {};
        }
        if (line.find(kPrompt2) != std::string_view::npos) {
            ++turn2_sends;
            return {
                R"({"type":"stream_event","parent_tool_use_id":null,"event":{"type":"message_start","message":{"id":"2wsr-t2"}}})",
                test::make_text_delta("Turn 2 ref=DUMMY_STEER_SECR"),
            };
        }
        return {};
    });

    bus::ManualClock clock(1'700'000'000'000ULL);

    engine::EngineConfig server_cfg;
    server_cfg.state_dir = state.path.string();
    server_cfg.game_dir = repo_root;
    server_cfg.day1_bridge_nova_clis = false;
    server_cfg.server_guid = "0193a6f2-4c1e-7d3b-9a52-61f0c8e2b911";
    server_cfg.clock_override = &clock;
    server_cfg.driver_process_host_override = &host;
    server_cfg.local_roster_window = true;

    engine::EngineConfig cfg_a = server_cfg;
    cfg_a.sync_client_id = "window-a";
    cfg_a.roster_selection_path = (state.path / "selection-a.bin").string();

    engine::EngineConfig cfg_b = server_cfg;
    cfg_b.sync_client_id = "window-b";
    cfg_b.roster_selection_path = (state.path / "selection-b.bin").string();

    std::uint64_t alpha_id = 0;
    std::vector<TranscriptSnapshot> expected_final;

    // Phases 1-3: Boot 2 windows, peer steer with split-chunk secret in Turn 1, Turn 2 with split-chunk secret.
    {
        engine::UnifiedServerEngine server(server_cfg);
        test::require(server.open().ok(), "open UnifiedServerEngine");
        test::require(server.shared_redactor() != nullptr, "shared redactor initialized");
        server.shared_redactor()->add_secret_view(kSecretName, kDummySecret);

        sync::MemoryChannelPair link_a;
        sync::MemoryChannelPair link_b;
        test::require(server.start_sync_channel(link_a.server_side(), make_server_options()).ok(),
                      "start sync channel for window-a");

        sync::ServerSync sync_b(server.store(), link_b.server_side(), make_server_options());
        sync_b.set_active_connection(2);
        sync_b.set_command_handler(make_submit_handler());
        test::require(sync_b.start().is_ok(), "start ServerSync for window-b");

        WindowPeer win_a(cfg_a);
        WindowPeer win_b(cfg_b);
        win_a.open(link_a.window_side());
        win_b.open(link_b.window_side());

        auto pump_all = [&](unsigned rounds = 12) {
            for (unsigned i = 0; i < rounds; ++i) {
                (void)server.tick_bus();
                server.pump_sync();
                test::require(sync_b.tick().is_ok(), "tick Window B ServerSync");
                win_a.render_frame();
                win_b.render_frame();
            }
        };

        for (unsigned i = 0; i < 64 && (!win_a.ready() || !win_b.ready()); ++i) {
            pump_all(1);
        }
        test::require(win_a.ready() && win_b.ready(), "Phase 1: both desktop windows synchronized");

        // Phase 1: Both windows view alpha in clean baseline state.
        const auto alpha_a = win_a.tab("alpha");
        const auto alpha_b = win_b.tab("alpha");
        test::require(alpha_a.session_id != 0 && alpha_a.session_id == alpha_b.session_id,
                      "Phase 1: both windows resolved identical alpha session_id");
        alpha_id = alpha_a.session_id;
        const std::string alpha_sid = std::to_string(alpha_id);
        win_a.select(alpha_a, [&] { pump_all(); });
        win_b.select(alpha_b, [&] { pump_all(); });
        require_no_raw_secret_anywhere(server, win_a, win_b, alpha_id, "Phase 1: baseline clean");

        // Phase 2: Window A submits Turn 1 -> split-chunk secret + peer steer beta -> alpha with split-chunk secret.
        win_a.type_and_submit(alpha_a, kPrompt1, [&] { pump_all(4); });
        test::require(turn1_sends == 1u && host.spawned_specs().size() == 1u,
                      "Phase 2: Turn 1 launched alpha once");
        for (unsigned i = 0; i < 64; ++i) {
            pump_all(1);
            const auto* va = win_a.transcript(alpha_id);
            const auto* vb = win_b.transcript(alpha_id);
            if (va && vb &&
                test::is_visible_stream_prefix(va->streaming_text(), "Pre-steer ") &&
                test::is_visible_stream_prefix(vb->streaming_text(), "Pre-steer ") &&
                win_a.cursor_look(alpha_id) == sync::CursorLook::Pulse &&
                win_b.cursor_look(alpha_id) == sync::CursorLook::Pulse) {
                break;
            }
        }
        require_no_raw_secret_anywhere(server, win_a, win_b, alpha_id,
                                       "Phase 2: pre-steer chunk 1 held back secret prefix on both windows");

        host.enqueue_stdout("alpha", test::make_text_delta("SECRET_888777666555 ok."));
        for (unsigned i = 0; i < 64; ++i) {
            pump_all(1);
            const auto* va = win_a.transcript(alpha_id);
            const auto* vb = win_b.transcript(alpha_id);
            if (va && vb &&
                va->streaming_text().find(kRedactedTag) != std::string::npos &&
                vb->streaming_text().find(kRedactedTag) != std::string::npos) {
                break;
            }
        }
        {
            const auto* va = win_a.transcript(alpha_id);
            const auto* vb = win_b.transcript(alpha_id);
            test::require(va && vb &&
                              va->streaming_text().find(kRedactedTag) != std::string::npos &&
                              vb->streaming_text().find(kRedactedTag) != std::string::npos,
                          "Phase 2: pre-steer chunk 2 flushed <STEER_TOKEN> live on both windows");
        }
        require_no_raw_secret_anywhere(server, win_a, win_b, alpha_id,
                                       "Phase 2: zero plaintext after pre-steer chunk 2");

        // Send peer steer beta -> alpha while Turn 1 is still open.
        bus::SendRequest sreq;
        sreq.from_ai = "beta";
        sreq.to = "alpha";
        sreq.subject = kPeerSubject;
        sreq.body = kPeerBody;
        test::require(server.bus().send(sreq).status.ok, "Phase 2: peer bus send beta -> alpha succeeded");
        for (unsigned i = 0; i < 64 && (alpha_peer_steers < 1u || peer_steer_uuid.empty()); ++i) {
            pump_all(1);
        }
        test::require(alpha_peer_steers == 1u && !peer_steer_uuid.empty(),
                      "Phase 2: peer steer delivered to alpha's open turn with command uuid");

        test::enqueue_completion(host, "alpha", "",
                                 std::string("Pre-steer token=") + kDummySecret + " ok.");
        pump_all(4);
        test::require(server.drivers().session(alpha_sid)->open_turn == 1,
                      "Phase 2: pre-steer boundary kept turn 1 open awaiting steer command_lifecycle");

        // Emit command_lifecycle started -> split-chunk post-steer secret -> completed -> result.
        host.enqueue_stdout(
            "alpha",
            std::string(R"({"type":"command_lifecycle","state":"started","command_uuid":")") +
                peer_steer_uuid + R"("})");
        host.enqueue_stdout(
            "alpha",
            R"({"type":"stream_event","parent_tool_use_id":null,"event":{"type":"message_start","message":{"id":"2wsr-steer"}}})");
        host.enqueue_stdout("alpha", test::make_text_delta("Post-steer key=DUMMY_STEER_SEC"));
        pump_all(4);
        require_no_raw_secret_anywhere(server, win_a, win_b, alpha_id,
                                       "Phase 2: zero plaintext after post-steer split chunk 1");

        host.enqueue_stdout("alpha", test::make_text_delta("RET_888777666555 done."));
        host.enqueue_stdout(
            "alpha",
            std::string(R"({"type":"command_lifecycle","state":"completed","command_uuid":")") +
                peer_steer_uuid + R"("})");
        host.enqueue_stdout(
            "alpha",
            R"({"type":"stream_event","parent_tool_use_id":null,"event":{"type":"content_block_stop","index":0}})");
        host.enqueue_stdout(
            "alpha",
            R"({"type":"stream_event","parent_tool_use_id":null,"event":{"type":"message_stop"}})");
        host.enqueue_stdout(
            "alpha",
            std::string(R"({"type":"result","subtype":"success","is_error":false,"result":"Post-steer key=)") +
                kDummySecret + R"( done."})");

        for (unsigned i = 0; i < 64; ++i) {
            pump_all(1);
            const auto* drv = server.drivers().session(alpha_sid);
            const auto* va = win_a.transcript(alpha_id);
            const auto* vb = win_b.transcript(alpha_id);
            if (drv && drv->open_turn == 0 && drv->next_turn == 2 &&
                va && vb && va->streaming_text().empty() && vb->streaming_text().empty() &&
                va->committed_entries().size() == 3u && vb->committed_entries().size() == 3u &&
                win_a.cursor_look(alpha_id) == sync::CursorLook::Grey &&
                win_b.cursor_look(alpha_id) == sync::CursorLook::Grey) {
                break;
            }
        }
        {
            const auto snap_a = snapshot_transcript(win_a.transcript(alpha_id));
            const auto snap_b = snapshot_transcript(win_b.transcript(alpha_id));
            test::require(snap_a.size() == 3u && transcripts_equal(snap_a, snap_b) &&
                              snap_a[1].text.find(kRedactedTag) != std::string::npos &&
                              snap_a[2].text.find(kRedactedTag) != std::string::npos &&
                              count_pending_outbox_rows(server.store()) == 0,
                          "Phase 2: steered Turn 1 settled identically with <STEER_TOKEN> on both windows");
        }
        require_no_raw_secret_anywhere(server, win_a, win_b, alpha_id,
                                       "Phase 2: zero plaintext anywhere after Turn 1 settlement");

        // Phase 3: Window B submits Turn 2 whose reply also streams a split-chunk secret.
        win_b.type_and_submit(alpha_b, kPrompt2, [&] { pump_all(4); });
        test::require(turn2_sends == 1u && host.spawned_specs().size() == 1u,
                      "Phase 3: Turn 2 reused warm alpha driver");
        require_no_raw_secret_anywhere(server, win_a, win_b, alpha_id,
                                       "Phase 3: zero plaintext after Turn 2 split chunk 1");

        test::enqueue_completion(host, "alpha", "ET_888777666555 settled.",
                                 std::string("Turn 2 ref=") + kDummySecret + " settled.");
        pump_all();

        {
            const auto snap_a = snapshot_transcript(win_a.transcript(alpha_id));
            const auto snap_b = snapshot_transcript(win_b.transcript(alpha_id));
            test::require(snap_a.size() == 5u && transcripts_equal(snap_a, snap_b) &&
                              snap_a[3].text == kPrompt2 &&
                              snap_a[4].text.find(kRedactedTag) != std::string::npos &&
                              snap_a[4].closed &&
                              win_a.cursor_look(alpha_id) == sync::CursorLook::Grey &&
                              win_b.cursor_look(alpha_id) == sync::CursorLook::Grey &&
                              count_pending_outbox_rows(server.store()) == 0 &&
                              host.spawned_specs().size() == 1u,
                          "Phase 3: Turn 2 settled identically with <STEER_TOKEN> on both windows");
            expected_final = snap_a;
        }
        require_no_raw_secret_anywhere(server, win_a, win_b, alpha_id,
                                       "Phase 3: zero plaintext anywhere after Turn 2 settlement");

        sync_b.stop();
        server.stop_sync_channel();
    }

    // Phase 4: Full server + both-window reopen preserves all redacted entries verbatim with zero leakage/replay.
    {
        engine::UnifiedServerEngine server(server_cfg);
        test::require(server.open().ok(), "Phase 4: reopen UnifiedServerEngine");
        test::require(server.shared_redactor() != nullptr, "Phase 4: shared redactor initialized");
        server.shared_redactor()->add_secret_view(kSecretName, kDummySecret);

        sync::MemoryChannelPair link_a;
        sync::MemoryChannelPair link_b;
        test::require(server.start_sync_channel(link_a.server_side(), make_server_options()).ok(),
                      "Phase 4: restart sync channel for window-a");

        sync::ServerSync sync_b(server.store(), link_b.server_side(), make_server_options());
        sync_b.set_active_connection(3);
        sync_b.set_command_handler(make_submit_handler());
        test::require(sync_b.start().is_ok(), "Phase 4: restart ServerSync for window-b");

        WindowPeer win_a(cfg_a);
        WindowPeer win_b(cfg_b);
        win_a.open(link_a.window_side());
        win_b.open(link_b.window_side());

        auto pump_all = [&](unsigned rounds = 12) {
            for (unsigned i = 0; i < rounds; ++i) {
                (void)server.tick_bus();
                server.pump_sync();
                test::require(sync_b.tick().is_ok(), "Phase 4: tick Window B ServerSync");
                win_a.render_frame();
                win_b.render_frame();
            }
        };

        for (unsigned i = 0; i < 64 && (!win_a.ready() || !win_b.ready()); ++i) {
            pump_all(1);
        }
        test::require(win_a.ready() && win_b.ready(), "Phase 4: both reopened windows synchronized");

        const auto alpha_a = win_a.tab("alpha");
        const auto alpha_b = win_b.tab("alpha");
        test::require(alpha_a.session_id == alpha_id && alpha_b.session_id == alpha_id,
                      "Phase 4: both reopened windows resolved identical alpha session_id");
        win_a.select(alpha_a, [&] { pump_all(); });
        win_b.select(alpha_b, [&] { pump_all(); });

        test::require(transcripts_equal(snapshot_transcript(win_a.transcript(alpha_id)), expected_final) &&
                          transcripts_equal(snapshot_transcript(win_b.transcript(alpha_id)), expected_final),
                      "Phase 4: both reopened windows preserved all redacted entries verbatim");
        require_no_raw_secret_anywhere(server, win_a, win_b, alpha_id,
                                       "Phase 4: zero plaintext leakage anywhere on reopen");
        test::require(turn1_sends == 1u && turn2_sends == 1u && alpha_peer_steers == 1u &&
                          host.spawned_specs().size() == 1u,
                      "Phase 4: zero duplicate driver spawns or prompt replay");

        sync_b.stop();
        server.stop_sync_channel();
    }
}

}  // namespace

int main(int argc, char** argv) {
    if (argc < 2) {
        std::cerr << "usage: " << argv[0] << " <repo-root>\n";
        return 2;
    }
    try {
        test_desktop_two_windows_steer_redaction(argv[1]);
    } catch (const std::exception& ex) {
        std::cerr << "FAIL: " << ex.what() << "\n";
        return 1;
    }
    std::cout << "PASS: app_engine_desktop_two_windows_steer_redaction_test\n";
    return 0;
}

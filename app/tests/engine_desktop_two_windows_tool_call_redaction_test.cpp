#include "app/tests/spoken_entries.h"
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

constexpr char kSecretName[] = "TOOL_API_KEY";
constexpr char kDummySecret[] = "DUMMY_TOOL_SECRET_777666555444";
constexpr char kRedactedTag[] = "<TOOL_API_KEY>";

constexpr char kTurn1Prompt[] = "Turn 1 from window-a: run tool call with secret-bearing output.";
constexpr char kTurn2Prompt[] = "Turn 2 from window-b: run second tool call referencing secret.";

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
    out.reserve(nexus::app::test::spoken(*tx).size());
    for (const auto& entry : nexus::app::test::spoken(*tx)) {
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
            for (const auto& entry : nexus::app::test::spoken(*view)) {
                test::require(entry.text.find(kDummySecret) == std::string::npos, context);
            }
        }
        if (const auto* ws = w->window_sync()) {
            if (const auto wraw = sync::whole_transcript_record(*ws, key); wraw.has_value()) {
                const std::string bytes(reinterpret_cast<const char*>(wraw->value.data()),
                                        wraw->value.size());
                test::require(bytes.find(kDummySecret) == std::string::npos, context);
            }
        }
    }
    if (const auto raw = sync::whole_transcript_record(server.store(), key); raw.has_value()) {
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

void test_desktop_two_windows_tool_call_redaction(const char* repo_root) {
    test::Scratch state("nexus-two-windows-tool-call-redaction");
    (void)test::write_roster_fixtures(
        state.path,
        R"({"version":2,"ais":[{"name":"alpha","accounts":["fixture"],"admin":true}]})");

    unsigned sends = 0;
    test::PerSessionMockHost host([&](const std::string& seat, std::string_view line) -> std::vector<std::string> {
        if (seat != "alpha") return {};
        if (line.find(kTurn1Prompt) != std::string_view::npos) {
            ++sends;
            return {
                R"({"type":"stream_event","parent_tool_use_id":null,"event":{"type":"message_start","message":{"id":"2wtcr-t1m1"}}})",
                test::make_text_delta("Pre-tool key=DUMMY_TOOL_"),
            };
        }
        if (line.find(kTurn2Prompt) != std::string_view::npos) {
            ++sends;
            return {
                R"({"type":"stream_event","parent_tool_use_id":null,"event":{"type":"message_start","message":{"id":"2wtcr-t2m1"}}})",
                test::make_text_delta("Turn 2 pre-tool=DUMMY_TOOL_"),
            };
        }
        return {};
    });

    bus::ManualClock clock(1'700'000'000'000ULL);

    engine::EngineConfig server_cfg;
    server_cfg.state_dir = state.path.string();
    server_cfg.game_dir = repo_root;
    server_cfg.day1_bridge_nova_clis = false;
    server_cfg.server_guid = "0193a6f2-4c1e-7d3b-9a52-61f0c8e2b955";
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

    // Phases 1-3: Boot 2 windows, Turn 1 tool call with secret redaction, Turn 2 tool call with secret redaction.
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

        const auto alpha_a = win_a.tab("alpha");
        const auto alpha_b = win_b.tab("alpha");
        test::require(alpha_a.session_id != 0 && alpha_a.session_id == alpha_b.session_id,
                      "Phase 1: both windows resolved identical alpha session_id");
        alpha_id = alpha_a.session_id;
        win_a.select(alpha_a, [&] { pump_all(); });
        win_b.select(alpha_b, [&] { pump_all(); });
        require_no_raw_secret_anywhere(server, win_a, win_b, alpha_id, "Phase 1: baseline clean");

        // Phase 2: Window A submits Turn 1 -> split-chunk pre-tool + tool_use/tool_result + split-chunk reply.
        win_a.type_and_submit(alpha_a, kTurn1Prompt, [&] { pump_all(4); });
        require_no_raw_secret_anywhere(server, win_a, win_b, alpha_id,
                                       "Phase 2: zero plaintext after pre-tool split chunk 1");

        host.enqueue_stdout("alpha", test::make_text_delta("SECRET_777666555444 ok."));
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
        require_no_raw_secret_anywhere(server, win_a, win_b, alpha_id,
                                       "Phase 2: zero plaintext after pre-tool split chunk 2");

        host.enqueue_stdout(
            "alpha",
            std::string(R"({"type":"assistant","message":{"id":"2wtcr-a1","content":[{"type":"tool_use","id":"toolu_red_1","name":"Bash","input":{"command":"echo )") +
                kDummySecret + R"("}}]}})");
        for (unsigned i = 0; i < 64; ++i) {
            pump_all(1);
            const auto* va = win_a.transcript(alpha_id);
            const auto* vb = win_b.transcript(alpha_id);
            if (va && vb && va->streaming_text().empty() && vb->streaming_text().empty() &&
                nexus::app::test::spoken(*va).size() == 2u && nexus::app::test::spoken(*vb).size() == 2u) {
                break;
            }
        }
        require_no_raw_secret_anywhere(server, win_a, win_b, alpha_id,
                                       "Phase 2: zero plaintext after tool_use #1");

        host.enqueue_stdout(
            "alpha",
            std::string(R"({"type":"user","message":{"content":[{"type":"tool_result","tool_use_id":"toolu_red_1","is_error":false,"content":"token=)") +
                kDummySecret + R"("}]}})");
        host.enqueue_stdout(
            "alpha",
            R"({"type":"stream_event","parent_tool_use_id":null,"event":{"type":"message_start","message":{"id":"2wtcr-t1m2"}}})");
        host.enqueue_stdout("alpha", test::make_text_delta("Post-tool ref=DUMMY_TOOL_SEC"));
        pump_all(4);
        require_no_raw_secret_anywhere(server, win_a, win_b, alpha_id,
                                       "Phase 2: zero plaintext after tool_result #1 and reply chunk 1");

        test::enqueue_completion(host, "alpha", "RET_777666555444 done.",
                                 std::string("Post-tool ref=") + kDummySecret + " done.");
        pump_all();

        {
            const auto snap_a = snapshot_transcript(win_a.transcript(alpha_id));
            const auto snap_b = snapshot_transcript(win_b.transcript(alpha_id));
            test::require(snap_a.size() == 3u && transcripts_equal(snap_a, snap_b) &&
                              snap_a[1].text.find(kRedactedTag) != std::string::npos &&
                              snap_a[2].text.find(kRedactedTag) != std::string::npos &&
                              win_a.cursor_look(alpha_id) == sync::CursorLook::Grey &&
                              win_b.cursor_look(alpha_id) == sync::CursorLook::Grey &&
                              count_pending_outbox_rows(server.store()) == 0u,
                          "Phase 2: Turn 1 settled identically with <TOOL_API_KEY> on both windows");
        }
        require_no_raw_secret_anywhere(server, win_a, win_b, alpha_id,
                                       "Phase 2: zero plaintext anywhere after Turn 1 settlement");

        // Phase 3: Window B submits Turn 2 -> second tool_use/tool_result + split-chunk reply on warm driver.
        win_b.type_and_submit(alpha_b, kTurn2Prompt, [&] { pump_all(4); });
        host.enqueue_stdout("alpha", test::make_text_delta("SECRET_777666555444 run."));
        pump_all(4);
        require_no_raw_secret_anywhere(server, win_a, win_b, alpha_id,
                                       "Phase 3: zero plaintext during Turn 2 pre-tool stream");

        host.enqueue_stdout(
            "alpha",
            std::string(R"({"type":"assistant","message":{"id":"2wtcr-a2","content":[{"type":"tool_use","id":"toolu_red_2","name":"Bash","input":{"command":"check )") +
                kDummySecret + R"("}}]}})");
        for (unsigned i = 0; i < 64; ++i) {
            pump_all(1);
            const auto* va = win_a.transcript(alpha_id);
            const auto* vb = win_b.transcript(alpha_id);
            if (va && vb && va->streaming_text().empty() && vb->streaming_text().empty() &&
                nexus::app::test::spoken(*va).size() == 5u && nexus::app::test::spoken(*vb).size() == 5u) {
                break;
            }
        }
        host.enqueue_stdout(
            "alpha",
            std::string(R"({"type":"user","message":{"content":[{"type":"tool_result","tool_use_id":"toolu_red_2","is_error":false,"content":"ok )") +
                kDummySecret + R"("}]}})");
        host.enqueue_stdout(
            "alpha",
            R"({"type":"stream_event","parent_tool_use_id":null,"event":{"type":"message_start","message":{"id":"2wtcr-t2m2"}}})");
        host.enqueue_stdout("alpha", test::make_text_delta("Turn 2 final=DUMMY_TOOL_SECR"));
        pump_all(4);
        require_no_raw_secret_anywhere(server, win_a, win_b, alpha_id,
                                       "Phase 3: zero plaintext during Turn 2 post-tool stream");

        test::enqueue_completion(host, "alpha", "ET_777666555444 settled.",
                                 std::string("Turn 2 final=") + kDummySecret + " settled.");
        pump_all();

        {
            const auto snap_a = snapshot_transcript(win_a.transcript(alpha_id));
            const auto snap_b = snapshot_transcript(win_b.transcript(alpha_id));
            test::require(snap_a.size() == 6u && transcripts_equal(snap_a, snap_b) &&
                              snap_a[3].text == kTurn2Prompt &&
                              snap_a[4].text.find(kRedactedTag) != std::string::npos &&
                              snap_a[5].text.find(kRedactedTag) != std::string::npos &&
                              snap_a[5].closed &&
                              sends == 2u && host.spawned_specs().size() == 1u &&
                              win_a.cursor_look(alpha_id) == sync::CursorLook::Grey &&
                              win_b.cursor_look(alpha_id) == sync::CursorLook::Grey &&
                              count_pending_outbox_rows(server.store()) == 0u,
                          "Phase 3: Turn 2 settled identically with <TOOL_API_KEY> on single warm driver");
            expected_final = snap_a;
        }
        require_no_raw_secret_anywhere(server, win_a, win_b, alpha_id,
                                       "Phase 3: zero plaintext anywhere after Turn 2 settlement");

        sync_b.stop();
        server.stop_sync_channel();
    }

    // Phase 4: Full server + both-window reopen preserves all 6 redacted entries verbatim with zero leakage/replay.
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
                      "Phase 4: both reopened windows preserved all 6 redacted entries verbatim");
        require_no_raw_secret_anywhere(server, win_a, win_b, alpha_id,
                                       "Phase 4: zero plaintext leakage anywhere on reopen");
        test::require(sends == 2u && host.spawned_specs().size() == 1u,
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
        test_desktop_two_windows_tool_call_redaction(argv[1]);
    } catch (const std::exception& ex) {
        std::cerr << "FAIL: " << ex.what() << "\n";
        return 1;
    }
    std::cout << "PASS: app_engine_desktop_two_windows_tool_call_redaction_test\n";
    return 0;
}

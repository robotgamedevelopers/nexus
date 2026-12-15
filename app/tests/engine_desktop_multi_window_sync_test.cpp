#include "app/engine/engine.h"

#include <atomic>
#include <chrono>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <memory>
#include <stdexcept>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#if !defined(_WIN32)
#include <stdlib.h>
#include <unistd.h>
#else
#include <process.h>
#endif

namespace {

using namespace nexus::app;
namespace ci = nexus::core::interface;
namespace fs = std::filesystem;

constexpr char kPrompt1[] = "Turn one from window A";
constexpr char kPartial1[] = "Alpha partial one ";
constexpr char kTail1[] = "settled.";
constexpr char kAnswer1[] = "Alpha partial one settled.";

constexpr char kPrompt2[] = "Turn two from window B";
constexpr char kPartial2[] = "Alpha partial two ";
constexpr char kTail2[] = "done.";
constexpr char kAnswer2[] = "Alpha partial two done.";

constexpr char kPrompt3[] = "Turn three while A disconnects";
constexpr char kPartial3[] = "Alpha partial three ";
constexpr char kTail3[] = "finished.";
constexpr char kAnswer3[] = "Alpha partial three finished.";

void require(bool ok, const char* message) {
    if (!ok) throw std::runtime_error(message);
}

class Scratch {
public:
    Scratch() {
        const auto base = fs::temp_directory_path();
#if !defined(_WIN32)
        std::string tmpl = (base / "nexus-multi-win-XXXXXX").string();
        std::vector<char> buf(tmpl.begin(), tmpl.end());
        buf.push_back('\0');
        char* created = ::mkdtemp(buf.data());
        require(created != nullptr, "cannot create multi-window scratch directory");
        path = fs::path(created);
#else
        static std::atomic<std::uint64_t> counter{0};
        const auto pid = static_cast<unsigned long>(_getpid());
        const auto stamp = std::chrono::steady_clock::now().time_since_epoch().count();
        for (unsigned attempt = 0; attempt < 64; ++attempt) {
            const auto seq = counter.fetch_add(1, std::memory_order_relaxed);
            auto candidate = base / ("nexus-multi-win-" + std::to_string(pid) + "-" +
                                     std::to_string(stamp) + "-" + std::to_string(seq));
            if (fs::create_directory(candidate)) {
                path = std::move(candidate);
                return;
            }
        }
        throw std::runtime_error("cannot create multi-window scratch directory");
#endif
    }
    ~Scratch() {
        std::error_code error;
        fs::remove_all(path, error);
    }
    Scratch(const Scratch&) = delete;
    Scratch& operator=(const Scratch&) = delete;
    fs::path path;
};

void write_fixture(const fs::path& path, std::string_view contents) {
    std::ofstream out(path);
    out << contents;
    out.close();
    require(static_cast<bool>(out), "cannot write synthetic fixture");
}

sync::ServerOptions make_server_options() {
    sync::ServerOptions options;
    options.expose_kind = [](std::string_view kind) {
        return kind == "roster" || kind == sync::kKindSessionCursor ||
               kind == sync::kKindSessionStatus || kind == sync::kKindSessionTranscript ||
               kind == sync::kKindSessionPromptQueue;
    };
    return options;
}

class WindowPeer {
public:
    explicit WindowPeer(const engine::EngineConfig& config) : window_(config) {}

    void open(sync::ChannelTransport& window_side) {
        require(window_.open(&window_side).ok(), "open desktop window engine");
    }

    void render_frame() {
        require(window_.render_surface_rgba("game/sprint/dashboard.star", "build_sprint_dashboard",
                                            "", ++frame_, 640, 360, rgba_, 1.0f, nullptr, true)
                    .ok(),
                "render desktop frame");
    }

    bool ready() {
        return window_.window_sync() != nullptr && window_.window_sync()->ready();
    }

    window::TabState tab(std::string_view title) const {
        for (const auto& t : window_.shell().tab_strip().tabs()) {
            if (t.group == window::TabGroup::Ai && t.title == title) return t;
        }
        throw std::runtime_error("configured AI tab did not appear");
    }

    void select_tab(const window::TabState& t) {
        require(window_.shell().select_tab(t.tab_id, 0).is_ok(), "select configured alpha tab");
    }

    std::uint64_t focused_session() const {
        return window_.shell().focused_composer_session();
    }

    void type_and_enter(const window::TabState& t, std::string_view prompt) {
        auto& shell = window_.shell();
        require(shell.focused_composer_session() == t.session_id, "composer owns alpha focus");
        ci::Input text;
        text.kind = ci::InputKind::text;
        text.text = std::string(prompt);
        window_.route_input(text);
        require(shell.draft_for_session(t.session_id).text == prompt, "typed text reached alpha draft");
        ci::Input enter;
        enter.kind = ci::InputKind::key_down;
        enter.key_sym = 13;
        window_.route_input(enter);
    }

    bool draft_empty(std::uint64_t session_id) {
        return window_.shell().draft_for_session(session_id).text.empty();
    }

    const window::SessionTranscript* transcript(std::uint64_t session_id) const {
        return window_.shell().find_transcript_for_session(session_id);
    }

private:
    engine::UnifiedWindowEngine window_;
    std::vector<std::uint8_t> rgba_;
    std::uint64_t frame_ = 0;
};

struct ExpectedEntry {
    window::TranscriptEntryKind kind;
    const char* text;
    bool closed;
};

bool is_visible_stream_prefix(std::string_view shown, std::string_view expected_prefix) {
    if (shown.empty() || shown.size() > expected_prefix.size()) return false;
    if (expected_prefix.size() > 4 && shown.size() + 4 < expected_prefix.size()) return false;
    return expected_prefix.compare(0, shown.size(), shown) == 0;
}

void require_transcript(const WindowPeer& peer,
                        std::uint64_t session_id,
                        const std::vector<ExpectedEntry>& expected,
                        std::string_view expected_streaming,
                        const char* context) {
    const auto* view = peer.transcript(session_id);
    require(view != nullptr, context);
    if (expected_streaming.empty()) {
        require(view->streaming_text().empty(), context);
    } else {
        require(is_visible_stream_prefix(view->streaming_text(), expected_streaming), context);
    }
    const auto& entries = view->committed_entries();
    require(entries.size() == expected.size(), context);
    for (std::size_t i = 0; i < expected.size(); ++i) {
        require(entries[i].kind == expected[i].kind, context);
        require(entries[i].text == expected[i].text, context);
        require(entries[i].closed == expected[i].closed, context);
    }
}

void enqueue_turn_completion(drivers::MockProcessHost& host,
                             std::string_view tail_delta,
                             std::string_view full_answer) {
    host.enqueue_stdout_all(
        std::string(R"({"type":"stream_event","parent_tool_use_id":null,"event":{"type":"content_block_delta","index":0,"delta":{"type":"text_delta","text":")") +
        std::string(tail_delta) + R"("}}})");
    host.enqueue_stdout_all(
        R"({"type":"stream_event","parent_tool_use_id":null,"event":{"type":"content_block_stop","index":0}})");
    host.enqueue_stdout_all(
        R"({"type":"stream_event","parent_tool_use_id":null,"event":{"type":"message_stop"}})");
    host.enqueue_stdout_all(
        std::string(R"({"type":"result","subtype":"success","is_error":false,"result":")") +
        std::string(full_answer) + R"("})");
}

void test_multi_window_live_sync(const char* repo_root) {
    Scratch state;
    const auto config_dir = state.path / "nexus-config";
    fs::create_directory(config_dir);
    write_fixture(config_dir / "accounts.json",
                  R"({"version":3,"owner":"pat","accounts":[{"name":"fixture","provider":"claude","billing":"subscription"}]})");
    // Make alpha admin so the mock launch specification runs without a platform wall wrapper.
    write_fixture(config_dir / "ais.json",
                  R"({"version":2,"ais":[{"name":"alpha","accounts":["fixture"],"admin":true},{"name":"beta","accounts":["fixture"],"admin":false}]})");
    const auto binary = (state.path.root_path() / "fixture/bin/claude").generic_string();
    write_fixture(config_dir / "driver-launch.json",
                  R"({"version":1,"binaries":{"claude":")" + binary + R"("}})");

    unsigned sends = 0;
    auto make_text_delta = [](std::string_view delta) -> std::string {
        return std::string(R"({"type":"stream_event","parent_tool_use_id":null,"event":{"type":"content_block_delta","index":0,"delta":{"type":"text_delta","text":")") +
               std::string(delta) + R"("}}})";
    };
    drivers::MockProcessHost host([&](std::string_view line) -> std::vector<std::string> {
        if (line.find(kPrompt1) != std::string_view::npos) {
            ++sends;
            return {
                R"({"type":"stream_event","parent_tool_use_id":null,"event":{"type":"message_start","message":{"id":"fixture-msg-1"}}})",
                make_text_delta(kPartial1),
            };
        }
        if (line.find(kPrompt2) != std::string_view::npos) {
            ++sends;
            return {
                R"({"type":"stream_event","parent_tool_use_id":null,"event":{"type":"message_start","message":{"id":"fixture-msg-2"}}})",
                make_text_delta(kPartial2),
            };
        }
        if (line.find(kPrompt3) != std::string_view::npos) {
            ++sends;
            return {
                R"({"type":"stream_event","parent_tool_use_id":null,"event":{"type":"message_start","message":{"id":"fixture-msg-3"}}})",
                make_text_delta(kPartial3),
            };
        }
        return {};
    });

    bus::ManualClock clock;
    engine::EngineConfig server_cfg;
    server_cfg.state_dir = state.path.string();
    server_cfg.game_dir = repo_root;
    server_cfg.day1_bridge_nova_clis = false;
    server_cfg.server_guid = "0193a6f2-4c1e-7d3b-9a52-61f0c8e2b7aa";
    server_cfg.clock_override = &clock;
    server_cfg.driver_process_host_override = &host;
    server_cfg.local_roster_window = true;

    engine::UnifiedServerEngine server(server_cfg);
    const auto opening = server.open();
    if (!opening.ok()) throw std::runtime_error("open server: " + opening.what);

    engine::EngineConfig cfg_a = server_cfg;
    cfg_a.sync_client_id = "window-a";
    cfg_a.roster_selection_path = (state.path / "selection-a.bin").string();

    engine::EngineConfig cfg_b = server_cfg;
    cfg_b.sync_client_id = "window-b";
    cfg_b.roster_selection_path = (state.path / "selection-b.bin").string();

    // Window A attaches via UnifiedServerEngine::start_sync_channel.
    auto link_a = std::make_unique<sync::MemoryChannelPair>();
    require(server.start_sync_channel(link_a->server_side(), make_server_options()).ok(),
            "start Window A sync channel");
    auto win_a = std::make_unique<WindowPeer>(cfg_a);
    win_a->open(link_a->window_side());

    // Window B attaches concurrently via a second ServerSync bound to the same A2 Store.
    sync::MemoryChannelPair link_b;
    sync::ServerSync sync_b(server.store(), link_b.server_side(), make_server_options());
    sync_b.set_active_connection(2);
    sync_b.set_command_handler(sync::make_submit_prompt_command_handler(
        [](const sync::SyncCommand&, const sync::SubmitPromptRequest& req, store::Transaction& tx) {
            if (!tx.get(drivers::DriverSessionManager::kSessionKind, req.session_id)) {
                return sync::Status::make(sync::Code::NotFound, "unknown session");
            }
            return sync::Status::ok();
        }));
    require(sync_b.start().is_ok(), "start Window B ServerSync");
    WindowPeer win_b(cfg_b);
    win_b.open(link_b.window_side());

    auto pump_all = [&]() {
        for (unsigned round = 0; round < 10; ++round) {
            server.pump_sync();
            require(sync_b.tick().is_ok(), "tick Window B ServerSync");
            if (win_a) win_a->render_frame();
            win_b.render_frame();
        }
    };

    pump_all();
    require(win_a->ready() && win_b.ready(), "both desktop windows became ready");

    const auto alpha_a = win_a->tab("alpha");
    const auto alpha_b = win_b.tab("alpha");
    require(alpha_a.session_id != 0 && alpha_a.session_id == alpha_b.session_id,
            "both windows resolved the same alpha session id");
    const std::uint64_t alpha_id = alpha_a.session_id;

    win_a->select_tab(alpha_a);
    win_b.select_tab(alpha_b);
    pump_all();
    require(win_a->focused_session() == alpha_id && win_b.focused_session() == alpha_id,
            "both windows focused alpha composer");
    require(sends == 0 && host.spawned_specs().empty(), "idle start launched no driver");

    // --- Turn 1: Window A submits; Window B observes prompt, live stream, and settled transcript ---
    win_a->type_and_enter(alpha_a, kPrompt1);
    pump_all();
    require(win_a->draft_empty(alpha_id), "turn 1 cleared Window A draft");
    require(sends == 1 && host.spawned_specs().size() == 1,
            "turn 1 produced one launch and one send");

    const std::vector<ExpectedEntry> turn1_streaming_entries = {
        {window::TranscriptEntryKind::Person, kPrompt1, true},
    };
    require_transcript(*win_a, alpha_id, turn1_streaming_entries, kPartial1,
                       "Window A displays turn 1 prompt and live stream");
    require_transcript(win_b, alpha_id, turn1_streaming_entries, kPartial1,
                       "Window B displays turn 1 prompt and live stream");

    enqueue_turn_completion(host, kTail1, kAnswer1);
    pump_all();

    const std::vector<ExpectedEntry> turn1_settled = {
        {window::TranscriptEntryKind::Person, kPrompt1, true},
        {window::TranscriptEntryKind::Ai, kAnswer1, true},
    };
    require_transcript(*win_a, alpha_id, turn1_settled, "",
                       "Window A settled turn 1 cleanly with 2 entries");
    require_transcript(win_b, alpha_id, turn1_settled, "",
                       "Window B settled turn 1 cleanly with 2 entries");
    require(sends == 1, "turn 1 settled with sends == 1");

    // --- Turn 2: Window B submits; Window A observes live stream and settled transcript ---
    win_b.type_and_enter(alpha_b, kPrompt2);
    pump_all();
    require(win_b.draft_empty(alpha_id), "turn 2 cleared Window B draft");
    require(sends == 2 && host.spawned_specs().size() == 1,
            "turn 2 reused live driver and incremented sends to 2");

    const std::vector<ExpectedEntry> turn2_streaming_entries = {
        {window::TranscriptEntryKind::Person, kPrompt1, true},
        {window::TranscriptEntryKind::Ai, kAnswer1, true},
        {window::TranscriptEntryKind::Person, kPrompt2, true},
    };
    require_transcript(*win_a, alpha_id, turn2_streaming_entries, kPartial2,
                       "Window A displays turn 2 prompt and live stream");
    require_transcript(win_b, alpha_id, turn2_streaming_entries, kPartial2,
                       "Window B displays turn 2 prompt and live stream");

    enqueue_turn_completion(host, kTail2, kAnswer2);
    pump_all();

    const std::vector<ExpectedEntry> turn2_settled = {
        {window::TranscriptEntryKind::Person, kPrompt1, true},
        {window::TranscriptEntryKind::Ai, kAnswer1, true},
        {window::TranscriptEntryKind::Person, kPrompt2, true},
        {window::TranscriptEntryKind::Ai, kAnswer2, true},
    };
    require_transcript(*win_a, alpha_id, turn2_settled, "",
                       "Window A settled turn 2 cleanly with 4 entries");
    require_transcript(win_b, alpha_id, turn2_settled, "",
                       "Window B settled turn 2 cleanly with 4 entries");
    require(sends == 2, "turn 2 settled with sends == 2");

    // --- Turn 3: Window B submits, Window A disconnects mid-turn, turn 3 settles, Window A reconnects ---
    win_b.type_and_enter(alpha_b, kPrompt3);
    pump_all();
    require(win_b.draft_empty(alpha_id), "turn 3 cleared Window B draft");
    require(sends == 3 && host.spawned_specs().size() == 1,
            "turn 3 incremented sends to 3 without relaunch");

    const std::vector<ExpectedEntry> turn3_streaming_entries = {
        {window::TranscriptEntryKind::Person, kPrompt1, true},
        {window::TranscriptEntryKind::Ai, kAnswer1, true},
        {window::TranscriptEntryKind::Person, kPrompt2, true},
        {window::TranscriptEntryKind::Ai, kAnswer2, true},
        {window::TranscriptEntryKind::Person, kPrompt3, true},
    };
    require_transcript(*win_a, alpha_id, turn3_streaming_entries, kPartial3,
                       "Window A saw turn 3 live stream before disconnect");
    require_transcript(win_b, alpha_id, turn3_streaming_entries, kPartial3,
                       "Window B saw turn 3 live stream");

    // Disconnect Window A mid-turn.
    // Note: keep retired link_a alive until start_sync_channel() replaces server_sync_
    // because UnifiedServerEngine::stop_sync_channel() currently stops without resetting server_sync_.
    server.stop_sync_channel();
    win_a.reset();
    auto retired_link_a = std::move(link_a);

    // Complete turn 3 while Window A is disconnected.
    enqueue_turn_completion(host, kTail3, kAnswer3);
    pump_all();

    const std::vector<ExpectedEntry> turn3_settled = {
        {window::TranscriptEntryKind::Person, kPrompt1, true},
        {window::TranscriptEntryKind::Ai, kAnswer1, true},
        {window::TranscriptEntryKind::Person, kPrompt2, true},
        {window::TranscriptEntryKind::Ai, kAnswer2, true},
        {window::TranscriptEntryKind::Person, kPrompt3, true},
        {window::TranscriptEntryKind::Ai, kAnswer3, true},
    };
    require_transcript(win_b, alpha_id, turn3_settled, "",
                       "Window B settled turn 3 with 6 entries while Window A disconnected");
    require(sends == 3, "turn 3 completion kept sends == 3");

    // Reconnect Window A with the same client_id and verify clean catch-up with zero duplicates or replay.
    link_a = std::make_unique<sync::MemoryChannelPair>();
    require(server.start_sync_channel(link_a->server_side(), make_server_options()).ok(),
            "restart Window A sync channel on reconnect");
    win_a = std::make_unique<WindowPeer>(cfg_a);
    win_a->open(link_a->window_side());
    pump_all();
    require(win_a->ready(), "reconnected Window A became ready");

    const auto alpha_a_reconnected = win_a->tab("alpha");
    require(alpha_a_reconnected.session_id == alpha_id,
            "reconnected Window A retained alpha session identity");
    require_transcript(*win_a, alpha_id, turn3_settled, "",
                       "reconnected Window A caught up cleanly to all 6 entries");
    require_transcript(win_b, alpha_id, turn3_settled, "",
                       "Window B still shows all 6 entries after Window A reconnect");
    require(sends == 3 && host.spawned_specs().size() == 1,
            "Window A reconnect caused zero prompt replay");

    server.stop_sync_channel();
    sync_b.stop();
}

}  // namespace

int main(int argc, char** argv) {
    try {
        require(argc == 2, "expected the Nexus source root");
        test_multi_window_live_sync(argv[1]);
        std::cout << "desktop multi-window live sync passed (turns 1-3 + mid-turn disconnect/reconnect, 6 entries, sends=3)\n";
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
}

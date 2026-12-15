#include "app/engine/engine.h"

#include <cerrno>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <functional>
#include <iostream>
#include <map>
#include <memory>
#include <stdexcept>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#ifndef _WIN32
#include <unistd.h>
#endif

namespace {

using namespace nexus::app;
namespace ci = nexus::core::interface;
namespace fs = std::filesystem;

constexpr char kTurn1Prompt[] = "Turn 1: finish while the window is disconnected.";
constexpr char kTurn1Chunk1[] = "chunk 1 - ";
constexpr char kTurn1Chunk2[] = "chunk 2 - done while disconnected.";
constexpr char kTurn1Answer[] = "chunk 1 - chunk 2 - done while disconnected.";

constexpr char kTurn2Prompt[] = "Turn 2: drop link before CommandAck and dedup.";
constexpr char kTurn2Chunk1[] = "turn 2 streaming - ";
constexpr char kTurn2Chunk2[] = "completed once after ack-loss reconnect.";
constexpr char kTurn2Answer[] = "turn 2 streaming - completed once after ack-loss reconnect.";

bool is_visible_stream_prefix(std::string_view shown, std::string_view expected_prefix) {
    if (shown.empty() || shown.size() > expected_prefix.size()) return false;
    if (expected_prefix.size() > 4 && shown.size() + 4 < expected_prefix.size()) return false;
    return expected_prefix.compare(0, shown.size(), shown) == 0;
}

void require(bool ok, const char* message) {
    if (!ok) throw std::runtime_error(message);
}

class Scratch {
public:
    Scratch() {
#ifndef _WIN32
        std::string tmpl = (fs::temp_directory_path() / "nexus-recon-mid-XXXXXX").string();
        std::vector<char> buf(tmpl.begin(), tmpl.end());
        buf.push_back('\0');
        char* created = ::mkdtemp(buf.data());
        if (!created) {
            throw std::runtime_error(std::string("mkdtemp failed: ") + std::strerror(errno));
        }
        path = created;
#else
        const auto base = fs::temp_directory_path();
        for (unsigned attempt = 0; attempt < 64; ++attempt) {
            auto candidate = base / ("nexus-recon-mid-" + std::to_string(attempt));
            if (fs::create_directory(candidate)) {
                path = std::move(candidate);
                return;
            }
        }
        throw std::runtime_error("cannot create mid-stream reconnect scratch directory");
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

class PerSessionMockHost : public drivers::ProcessHost {
public:
    using ReplyFn = std::function<std::vector<std::string>(const std::string& seat, std::string_view line)>;

    explicit PerSessionMockHost(ReplyFn on_write) : on_write_(std::move(on_write)) {}

    drivers::Status spawn(const drivers::HarnessLaunchSpec& spec, const std::vector<int>& preserve_fds,
                          std::unique_ptr<drivers::ProcessHandle>& out) override {
        (void)preserve_fds;
        const std::string seat = fs::path(spec.cwd).filename().string();
        spawned_.push_back(spec);
        auto handle = std::make_unique<Handle>(*this, seat, next_pid_++);
        handles_[seat] = handle.get();
        out = std::move(handle);
        return drivers::Status::ok();
    }

    void enqueue_stdout(const std::string& seat, std::string line) {
        auto it = handles_.find(seat);
        require(it != handles_.end() && it->second != nullptr, "target mock driver is not alive");
        it->second->stdout_lines.push_back(std::move(line));
    }

    const std::vector<drivers::HarnessLaunchSpec>& spawned_specs() const { return spawned_; }

private:
    class Handle : public drivers::ProcessHandle {
    public:
        Handle(PerSessionMockHost& host, std::string seat, std::int64_t pid)
            : host_(host), seat_(std::move(seat)), pid_(pid) {}
        ~Handle() override {
            auto it = host_.handles_.find(seat_);
            if (it != host_.handles_.end() && it->second == this) {
                host_.handles_.erase(it);
            }
        }

        drivers::Status write_line(std::string_view line) override {
            if (exited_) return drivers::Status::failed("mock driver already exited");
            if (host_.on_write_) {
                for (auto& reply : host_.on_write_(seat_, line)) {
                    stdout_lines.push_back(std::move(reply));
                }
            }
            return drivers::Status::ok();
        }

        drivers::Status close_stdin() override { return drivers::Status::ok(); }

        drivers::Status read_lines(int timeout_ms, std::vector<std::string>& lines_out,
                                   bool& eof_out) override {
            (void)timeout_ms;
            lines_out.clear();
            if (!stdout_lines.empty()) {
                lines_out.swap(stdout_lines);
            }
            eof_out = exited_ && lines_out.empty();
            return drivers::Status::ok();
        }

        drivers::ProcessExit poll_exit() override {
            drivers::ProcessExit ex;
            ex.exited = exited_;
            if (exited_) ex.status = 0;
            return ex;
        }

        drivers::Status terminate(bool force = false) override {
            (void)force;
            exited_ = true;
            return drivers::Status::ok();
        }

        std::int64_t pid() const override { return pid_; }

        std::vector<std::string> stdout_lines;

    private:
        PerSessionMockHost& host_;
        std::string seat_;
        std::int64_t pid_;
        bool exited_ = false;
    };

    ReplyFn on_write_;
    std::int64_t next_pid_ = 6100;
    std::vector<drivers::HarnessLaunchSpec> spawned_;
    std::map<std::string, Handle*> handles_;
};

sync::ServerOptions make_desktop_sync_options() {
    sync::ServerOptions options;
    options.expose_kind = [](std::string_view kind) {
        return kind == "roster" || kind == sync::kKindSessionCursor ||
               kind == sync::kKindSessionStatus || kind == sync::kKindSessionTranscript ||
               kind == sync::kKindSessionPromptQueue;
    };
    return options;
}

class Desktop {
public:
    Desktop(engine::UnifiedServerEngine& server, const engine::EngineConfig& config)
        : server_(server), window_(config) {
        require(server_.start_sync_channel(link_.server_side(), make_desktop_sync_options()).ok(),
                "start local WindowSync server");
        require(window_.open(&link_.window_side()).ok(), "open desktop window engine");
        pump();
        require(window_.window_sync()->ready(), "desktop WindowSync became ready");
    }
    ~Desktop() { server_.stop_sync_channel(); }

    void pump() {
        for (unsigned round = 0; round < 8; ++round) {
            server_.pump_sync();
            render_once();
        }
    }

    template <typename Pred>
    bool pump_until(Pred&& pred, unsigned max_rounds = 32) {
        for (unsigned round = 0; round < max_rounds; ++round) {
            if (pred()) return true;
            server_.pump_sync();
            render_once();
        }
        return pred();
    }

    void render_once() {
        require(window_.render_surface_rgba("game/sprint/dashboard.star", "build_sprint_dashboard",
                                            "", ++frame_, 640, 360, rgba_, 1.0f, nullptr, true).ok(),
                "render desktop frame");
    }

    window::TabState tab(std::string_view title) const {
        for (const auto& t : window_.shell().tab_strip().tabs()) {
            if (t.group == window::TabGroup::Ai && t.title == title) return t;
        }
        throw std::runtime_error("configured AI tab did not appear");
    }

    void select(const window::TabState& t) {
        auto& shell = window_.shell();
        require(shell.select_tab(t.tab_id, 0).is_ok(), "select AI tab");
        pump();
        require(shell.focused_composer_session() == t.session_id,
                "selected tab composer owns focus");
    }

    void type_and_press_enter_without_pump(const window::TabState& t, std::string_view prompt) {
        select(t);
        ci::Input text;
        text.kind = ci::InputKind::text;
        text.text = std::string(prompt);
        window_.route_input(text);
        require(window_.shell().draft_for_session(t.session_id).text == prompt,
                "typed text reached selected session draft");
        ci::Input enter;
        enter.kind = ci::InputKind::key_down;
        enter.key_sym = 13;
        window_.route_input(enter);
    }

    void type_and_submit(const window::TabState& t, std::string_view prompt) {
        type_and_press_enter_without_pump(t, prompt);
        pump();
        require(window_.shell().draft_for_session(t.session_id).text.empty(),
                "accepted prompt cleared selected session draft");
    }

    void drop_link_and_reconnect_server_side() {
        link_.drop_channel_queues(sync::kChannelCmd);
        link_.drop_channel_queues(sync::kChannelState);
        server_.stop_sync_channel();
        require(server_.start_sync_channel(link_.server_side(), make_desktop_sync_options()).ok(),
                "restart local WindowSync server after link drop");
        window_.window_sync()->on_link_reconnected();
    }

    sync::WindowSync* window_sync() { return window_.window_sync(); }
    window::WindowShell& shell() { return window_.shell(); }
    const window::WindowShell& shell() const { return window_.shell(); }

    const window::SessionTranscript* transcript(std::uint64_t id) const {
        return window_.shell().find_transcript_for_session(id);
    }

private:
    engine::UnifiedServerEngine& server_;
    sync::MemoryChannelPair link_;
    engine::UnifiedWindowEngine window_;
    std::vector<std::uint8_t> rgba_;
    std::uint64_t frame_ = 0;
};

void test_midstream_disconnect_reconnect_and_multiturn(const char* repo_root) {
    Scratch state;
    const auto config_dir = state.path / "nexus-config";
    fs::create_directory(config_dir);
    write_fixture(config_dir / "accounts.json",
                  R"({"version":3,"owner":"pat","accounts":[{"name":"fixture","provider":"claude","billing":"subscription"}]})");
    write_fixture(config_dir / "ais.json",
                  R"({"version":2,"ais":[{"name":"alpha","accounts":["fixture"],"admin":true}]})");
    const auto binary = (state.path.root_path() / "fixture/bin/claude").generic_string();
    write_fixture(config_dir / "driver-launch.json",
                  R"({"version":1,"binaries":{"claude":")" + binary + R"("}})");

    unsigned alpha_sends = 0;
    PerSessionMockHost host([&](const std::string& seat, std::string_view line) -> std::vector<std::string> {
        if (seat != "alpha") return {};
        if (line.find(kTurn1Prompt) != std::string_view::npos) {
            ++alpha_sends;
            return {
                R"({"type":"stream_event","parent_tool_use_id":null,"event":{"type":"message_start","message":{"id":"alpha-t1"}}})",
                std::string(R"({"type":"stream_event","parent_tool_use_id":null,"event":{"type":"content_block_delta","index":0,"delta":{"type":"text_delta","text":")") + kTurn1Chunk1 + R"("}}})",
            };
        }
        if (line.find(kTurn2Prompt) != std::string_view::npos) {
            ++alpha_sends;
            return {
                R"({"type":"stream_event","parent_tool_use_id":null,"event":{"type":"message_start","message":{"id":"alpha-t2"}}})",
                std::string(R"({"type":"stream_event","parent_tool_use_id":null,"event":{"type":"content_block_delta","index":0,"delta":{"type":"text_delta","text":")") + kTurn2Chunk1 + R"("}}})",
            };
        }
        return {};
    });

    bus::ManualClock clock;
    engine::EngineConfig config;
    config.state_dir = state.path.string();
    config.game_dir = repo_root;
    config.day1_bridge_nova_clis = false;
    config.server_guid = "0193a6f2-4c1e-7d3b-9a52-61f0c8e2b7cc";
    config.clock_override = &clock;
    config.driver_process_host_override = &host;
    config.local_roster_window = true;

    std::uint64_t alpha_id = 0;
    {
        engine::UnifiedServerEngine server(config);
        const auto opening = server.open();
        if (!opening.ok()) throw std::runtime_error("fresh server: " + opening.what);

        // 1. Start turn 1 and observe partial streaming while turn 1 is still open.
        {
            Desktop desktop(server, config);
            const auto alpha = desktop.tab("alpha");
            alpha_id = alpha.session_id;
            require(alpha_id != 0, "alpha has a valid primary session");

            desktop.type_and_submit(alpha, kTurn1Prompt);
            require(alpha_sends == 1 && host.spawned_specs().size() == 1,
                    "turn 1 spawned alpha driver once");
            require(desktop.pump_until([&] {
                        const auto* st = desktop.transcript(alpha_id);
                        return st && is_visible_stream_prefix(st->streaming_text(), kTurn1Chunk1);
                    }),
                    "turn 1 displayed partial chunk 1 before disconnect");
            const auto* drv_open = server.drivers().session(std::to_string(alpha_id));
            require(drv_open && drv_open->open_turn == 1,
                    "turn 1 is still open before window disconnects");
        }
        // Desktop destroyed here -> window is now disconnected while turn 1 is still open.

        // 2. Feed chunk 2 + Done while disconnected and tick the server engine.
        host.enqueue_stdout("alpha", std::string(R"({"type":"stream_event","parent_tool_use_id":null,"event":{"type":"content_block_delta","index":0,"delta":{"type":"text_delta","text":")") + kTurn1Chunk2 + R"("}}})");
        host.enqueue_stdout("alpha", R"({"type":"stream_event","parent_tool_use_id":null,"event":{"type":"content_block_stop","index":0}})");
        host.enqueue_stdout("alpha", R"({"type":"stream_event","parent_tool_use_id":null,"event":{"type":"message_stop"}})");
        host.enqueue_stdout("alpha", std::string(R"({"type":"result","subtype":"success","is_error":false,"result":")") + kTurn1Answer + R"("})");
        // Exercise pump_sync() while disconnected (regression for stop_sync_channel() UAF).
        for (unsigned i = 0; i < 6; ++i) {
            server.pump_sync();
        }
        const auto* drv_settled = server.drivers().session(std::to_string(alpha_id));
        require(drv_settled && drv_settled->open_turn == 0 && drv_settled->next_turn == 2 &&
                    drv_settled->transcript.size() == 2 &&
                    drv_settled->transcript[0].text == kTurn1Prompt &&
                    drv_settled->transcript[1].text == kTurn1Answer,
                "server completed turn 1 cleanly while window was disconnected");
        require(alpha_sends == 1, "disconnected server polling did not replay turn 1");

        // 3. Reconnect window -> catches up cleanly to sealed turn 1 with zero duplicates.
        {
            Desktop desktop(server, config);
            const auto alpha = desktop.tab("alpha");
            require(alpha.session_id == alpha_id, "reconnected window sees same alpha session");
            desktop.select(alpha);

            const auto* t1_view = desktop.transcript(alpha_id);
            require(t1_view && t1_view->streaming_text().empty(),
                    "reconnected window sees sealed turn 1 with empty streaming text");
            const auto& t1_entries = t1_view->committed_entries();
            require(t1_entries.size() == 2 &&
                        t1_entries[0].kind == window::TranscriptEntryKind::Person &&
                        t1_entries[0].text == kTurn1Prompt &&
                        t1_entries[1].kind == window::TranscriptEntryKind::Ai &&
                        t1_entries[1].closed && t1_entries[1].text == kTurn1Answer,
                    "reconnected window caught up to complete turn 1 with zero duplicates");
            require(alpha_sends == 1, "reconnect did not replay turn 1");

            // 4. Submit turn 2, let server execute it, then drop link BEFORE CommandAck reaches window.
            desktop.type_and_press_enter_without_pump(alpha, kTurn2Prompt);
            require(desktop.window_sync()->pending_command_count() >= 1,
                    "turn 2 command is pending before server ack reaches window");

            // Server receives sync.cmd, commits + dispatches turn 2, and enqueues CommandAck.
            server.pump_sync();
            require(alpha_sends == 2, "server dispatched turn 2 before link drop");
            require(desktop.window_sync()->pending_command_count() >= 1,
                    "window still awaits CommandAck before link drop");

            // Drop the link so CommandAck is lost in flight, then reconnect: window resends turn 2
            // with the same dedup key and ServerSync must execute it exactly once (alpha_sends stays 2).
            desktop.drop_link_and_reconnect_server_side();
            desktop.pump();

            require(desktop.window_sync()->pending_command_count() == 0,
                    "retransmitted turn 2 settled with deduplicated CommandAck");
            require(desktop.shell().draft_for_session(alpha_id).text.empty(),
                    "deduplicated CommandAck cleared turn 2 draft");
            require(alpha_sends == 2 && host.spawned_specs().size() == 1,
                    "ack-loss reconnect executed turn 2 exactly once with zero duplicate dispatch");

            require(desktop.pump_until([&] {
                        const auto* st = desktop.transcript(alpha_id);
                        return st && is_visible_stream_prefix(st->streaming_text(), kTurn2Chunk1);
                    }),
                    "turn 2 streaming chunk 1 visible after ack-loss reconnect");

            // Complete turn 2 and verify all 4 entries in exact order.
            host.enqueue_stdout("alpha", std::string(R"({"type":"stream_event","parent_tool_use_id":null,"event":{"type":"content_block_delta","index":0,"delta":{"type":"text_delta","text":")") + kTurn2Chunk2 + R"("}}})");
            host.enqueue_stdout("alpha", R"({"type":"stream_event","parent_tool_use_id":null,"event":{"type":"content_block_stop","index":0}})");
            host.enqueue_stdout("alpha", R"({"type":"stream_event","parent_tool_use_id":null,"event":{"type":"message_stop"}})");
            host.enqueue_stdout("alpha", std::string(R"({"type":"result","subtype":"success","is_error":false,"result":")") + kTurn2Answer + R"("})");
            desktop.pump();

            const auto* t2_done = desktop.transcript(alpha_id);
            require(t2_done && t2_done->streaming_text().empty(),
                    "turn 2 completed and cleared streaming text");
            const auto& entries = t2_done->committed_entries();
            require(entries.size() == 4 &&
                        entries[0].kind == window::TranscriptEntryKind::Person &&
                        entries[0].text == kTurn1Prompt &&
                        entries[1].kind == window::TranscriptEntryKind::Ai &&
                        entries[1].closed && entries[1].text == kTurn1Answer &&
                        entries[2].kind == window::TranscriptEntryKind::Person &&
                        entries[2].text == kTurn2Prompt &&
                        entries[3].kind == window::TranscriptEntryKind::Ai &&
                        entries[3].closed && entries[3].text == kTurn2Answer,
                    "alpha transcript contains all 4 entries in exact turn order");
        }
    }

    // 5. Reopen server + desktop window on the same state_dir: both turns persist with zero replay.
    {
        engine::UnifiedServerEngine server(config);
        const auto opening = server.open();
        if (!opening.ok()) throw std::runtime_error("reopened server: " + opening.what);
        Desktop desktop(server, config);

        const auto alpha = desktop.tab("alpha");
        require(alpha.session_id == alpha_id, "reopened roster retained alpha session identity");
        desktop.select(alpha);

        const auto* view = desktop.transcript(alpha_id);
        require(view && view->streaming_text().empty(), "reopened transcript has empty streaming text");
        const auto& entries = view->committed_entries();
        require(entries.size() == 4 &&
                    entries[0].text == kTurn1Prompt && entries[1].text == kTurn1Answer &&
                    entries[2].text == kTurn2Prompt && entries[3].text == kTurn2Answer,
                "reopened desktop window preserved both turns in exact order");

        const auto* durable = server.drivers().session(std::to_string(alpha_id));
        require(durable && durable->open_turn == 0 && durable->next_turn == 3 &&
                    durable->transcript.size() == 4 &&
                    durable->transcript[0].text == kTurn1Prompt &&
                    durable->transcript[1].text == kTurn1Answer &&
                    durable->transcript[2].text == kTurn2Prompt &&
                    durable->transcript[3].text == kTurn2Answer,
                "reopened driver store preserved both completed turns");
        require(alpha_sends == 2 && host.spawned_specs().size() == 1,
                "reopen did not replay turn 1 or turn 2");
    }
}

}  // namespace

int main(int argc, char** argv) {
    try {
        require(argc == 2, "expected the Nexus source root");
        test_midstream_disconnect_reconnect_and_multiturn(argv[1]);
        std::cout << "desktop mid-stream disconnect/reconnect and multi-turn: 5/5 phases passed\n";
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
}

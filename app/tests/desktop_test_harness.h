#pragma once

#include "app/engine/engine.h"
#include "claude_token_fixture.h"
#include "app/engine/window_record_kinds.h"
#include "desktop_send.h"
#include "desktop_stream_wait.h"

#include <atomic>
#include <chrono>
#include <cstdint>
#include <deque>
#include <filesystem>
#include <fstream>
#include <functional>
#include <map>
#include <memory>
#include <optional>
#include <stdexcept>
#include <string>
#include <thread>
#include <string_view>
#include <utility>
#include <vector>

#if !defined(_WIN32)
#include <stdlib.h>
#include <unistd.h>
#else
#include <process.h>
#endif

namespace nexus::app::test {

inline void require(bool ok, const char* message) {
    if (!ok) throw std::runtime_error(message);
}

class Scratch {
public:
    explicit Scratch(std::string_view prefix = "nexus-desktop") {
        namespace fs = std::filesystem;
        const auto base = fs::temp_directory_path();
#if !defined(_WIN32)
        std::string tmpl = (base / (std::string(prefix) + "-XXXXXX")).string();
        std::vector<char> buf(tmpl.begin(), tmpl.end());
        buf.push_back('\0');
        char* created = ::mkdtemp(buf.data());
        require(created != nullptr, "cannot create desktop test scratch directory");
        path = fs::path(created);
#else
        static std::atomic<std::uint64_t> counter{0};
        const auto pid = static_cast<unsigned long>(_getpid());
        const auto stamp = std::chrono::steady_clock::now().time_since_epoch().count();
        for (unsigned attempt = 0; attempt < 64; ++attempt) {
            const auto seq = counter.fetch_add(1, std::memory_order_relaxed);
            auto candidate = base / (std::string(prefix) + "-" + std::to_string(pid) + "-" +
                                     std::to_string(stamp) + "-" + std::to_string(seq));
            if (fs::create_directory(candidate)) {
                path = std::move(candidate);
                return;
            }
        }
        throw std::runtime_error("cannot create desktop test scratch directory");
#endif
    }
    ~Scratch() {
        std::error_code error;
        std::filesystem::remove_all(path, error);
    }
    Scratch(const Scratch&) = delete;
    Scratch& operator=(const Scratch&) = delete;

    std::filesystem::path path;
};

inline void write_fixture(const std::filesystem::path& path, std::string_view contents) {
    std::ofstream out(path);
    out << contents;
    out.close();
    require(static_cast<bool>(out), "cannot write synthetic fixture");
}

inline std::string write_roster_fixtures(const std::filesystem::path& state_dir,
                                         std::string_view ais_json) {
    namespace fs = std::filesystem;
    const auto config_dir = state_dir / "nexus-config";
    fs::create_directory(config_dir);
    write_fixture(config_dir / "accounts.json",
                  R"({"version":3,"owner":"pat","accounts":[{"name":"fixture","provider":"claude","billing":"subscription"}]})");
    write_fixture(config_dir / "ais.json", ais_json);
    const auto binary = (state_dir.root_path() / "fixture/bin/claude").generic_string();
    write_fixture(config_dir / "driver-launch.json",
                  R"({"version":1,"binaries":{"claude":")" + binary + R"("}})");
    store_claude_fixture_tokens(config_dir);
    return binary;
}

class PerSessionMockHost final : public drivers::ProcessHost {
public:
    using ReplyFn = std::function<std::vector<std::string>(const std::string& seat, std::string_view line)>;

    explicit PerSessionMockHost(ReplyFn on_write) : on_write_(std::move(on_write)) {}

    drivers::Status spawn(const drivers::HarnessLaunchSpec& spec, const std::vector<int>& preserve_fds,
                          std::unique_ptr<drivers::ProcessHandle>& out) override {
        (void)preserve_fds;
        const std::string seat = std::filesystem::path(spec.cwd).filename().string();
        spawned_.push_back(spec);
        auto handle = std::make_unique<Handle>(*this, seat, next_pid_++);
        handles_[seat] = handle.get();
        out = std::move(handle);
        return drivers::Status::ok();
    }

    drivers::Status adopt(const drivers::HandoverProcessState&, std::unique_ptr<drivers::ProcessHandle>&) override {
        return drivers::Status::refused("adopt unused in fixture");
    }

    void enqueue_stdout(const std::string& seat, std::string line) {
        auto it = handles_.find(seat);
        require(it != handles_.end() && it->second != nullptr, "target mock driver is not alive");
        it->second->stdout_lines.push_back(std::move(line));
    }

    void inject_exit(const std::string& seat, int code) {
        auto it = handles_.find(seat);
        require(it != handles_.end() && it->second != nullptr, "target mock driver is not alive");
        it->second->exited = true;
        it->second->exit_status = code;
    }

    bool seat_alive(const std::string& seat) const {
        auto it = handles_.find(seat);
        return it != handles_.end() && it->second != nullptr && !it->second->exited;
    }

    unsigned terminate_count() const { return terminate_count_; }
    const std::vector<drivers::HarnessLaunchSpec>& spawned_specs() const { return spawned_; }

private:
    class Handle final : public drivers::ProcessHandle {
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
            if (exited) return drivers::Status::failed("mock process exited");
            if (host_.on_write_) {
                for (auto& reply : host_.on_write_(seat_, line)) {
                    stdout_lines.push_back(std::move(reply));
                }
            }
            return drivers::Status::ok();
        }

        drivers::Status close_stdin() override {
            if (!exited) {  // a harness ends with its input
                exited = true;
                exit_status = 0;
            }
            return drivers::Status::ok();
        }

        drivers::Status read_lines(int, std::vector<std::string>& lines_out, bool& eof_out) override {
            lines_out.clear();
            while (!stdout_lines.empty()) {
                lines_out.push_back(std::move(stdout_lines.front()));
                stdout_lines.pop_front();
            }
            eof_out = exited && stdout_lines.empty();
            return drivers::Status::ok();
        }

        drivers::ProcessExit poll_exit() override {
            return drivers::ProcessExit{exited, exit_status, exit_signal};
        }

        drivers::Status terminate(bool force) override {
            ++host_.terminate_count_;
            if (!exited) {
                exited = true;
                exit_signal = force ? 9 : 15;
            }
            return drivers::Status::ok();
        }

        std::int64_t pid() const override { return pid_; }

        drivers::Status detach_for_handover(drivers::HandoverProcessState&) override {
            return drivers::Status::refused("handover unused in fixture");
        }

        std::deque<std::string> stdout_lines;
        bool exited = false;
        std::optional<int> exit_status;
        std::optional<int> exit_signal;

    private:
        PerSessionMockHost& host_;
        std::string seat_;
        std::int64_t pid_;
    };

    ReplyFn on_write_;
    std::int64_t next_pid_ = 6001;
    unsigned terminate_count_ = 0;
    std::vector<drivers::HarnessLaunchSpec> spawned_;
    std::map<std::string, Handle*> handles_;
};

// Every byte the store holds of a driver session: its record and its transcript's entries, live or not.
inline std::string stored_session_bytes(engine::UnifiedServerEngine& server, const std::string& sid) {
    const auto head = server.store().get(drivers::DriverSessionManager::kSessionKind, sid);
    require(head.has_value(), "the driver session is in the store");
    std::string out(head->value.begin(), head->value.end());
    for (const auto& entry : server.store().list(drivers::kTranscriptEntryKind, sid + "/")) {
        out.append(entry.value.begin(), entry.value.end());
    }
    return out;
}

inline std::string make_text_delta(std::string_view delta) {
    return std::string(R"({"type":"stream_event","parent_tool_use_id":null,"event":{"type":"content_block_delta","index":0,"delta":{"type":"text_delta","text":")") +
           std::string(delta) + R"("}}})";
}

inline void enqueue_completion(PerSessionMockHost& host,
                               const std::string& seat,
                               std::string_view tail_delta,
                               std::string_view full_answer) {
    if (!tail_delta.empty()) {
        host.enqueue_stdout(seat, make_text_delta(tail_delta));
    }
    host.enqueue_stdout(
        seat, R"({"type":"stream_event","parent_tool_use_id":null,"event":{"type":"content_block_stop","index":0}})");
    host.enqueue_stdout(
        seat, R"({"type":"stream_event","parent_tool_use_id":null,"event":{"type":"message_stop"}})");
    host.enqueue_stdout(
        seat, std::string(R"({"type":"result","subtype":"success","is_error":false,"result":")") +
                  std::string(full_answer) + R"("})");
}

class Desktop {
public:
    // The window reads what the server's own list exposes (engine/window_record_kinds.h), so a test never
    // passes by reading a kind no real window gets; `expose`, when given, replaces it.
    Desktop(engine::UnifiedServerEngine& server, const engine::EngineConfig& config,
            const std::vector<std::uint8_t>* handover = nullptr,
            std::function<bool(std::string_view)> expose = {})
        : server_(server), window_(config) {
        sync::ServerOptions options;
        if (expose) options.expose_kind = std::move(expose);
        else options.expose_kind = engine::local_window_record_kind;
        require(server_.start_sync_channel(link_.server_side(), std::move(options)).ok(),
                "start local WindowSync server");
        require(window_.open(&link_.window_side(), /*await_handover=*/handover != nullptr).ok(),
                "open desktop window engine");
        if (handover) require(window_.restore_handover(*handover).ok(), "restore desktop handover");
        pump();
        require(window_.window_sync() && window_.window_sync()->ready(), "desktop WindowSync became ready");
    }
    ~Desktop() { server_.stop_sync_channel(); }

    sync::MemoryChannelPair& link() { return link_; }

    // A dashboard's tab with no server's list behind it, for a test that needs a tab that is no AI's.
    void open_board() {
        window::TabState board;
        board.tab_id = 1;
        board.group = window::TabGroup::Dashboard;
        board.title = "Dashboard";
        require(window_.shell().open_tab(board).is_ok(), "open a dashboard's tab");
    }

    void render_once() {
        require(window_.render_surface_rgba("scripts/sprint/dashboard.star", "build_sprint_dashboard",
                                            "", ++frame_, 640, 360, rgba_, 1.0f, nullptr, true)
                    .ok(),
                "render desktop frame");
    }

    void pump(unsigned rounds = 8) {
        for (unsigned round = 0; round < rounds; ++round) turn();
    }
    // As the server's loop goes round: what its jobs have done is taken in too.
    void turn() {
        server_.pump_sync();
        (void)server_.drain_async_completions();
        render_once();
    }

    template <class Pred>
    bool pump_until(Pred&& pred, unsigned max_rounds = 48) {
        for (unsigned i = 0; i < max_rounds; ++i) {
            if (pred()) return true;
            turn();
            // What a job does on its own thread (a look at a login, before a driver starts) needs time of its own.
            if (i >= 8) std::this_thread::sleep_for(std::chrono::milliseconds(2));
        }
        return pred();
    }

    // pump_until where the server's jobs are run by hand: what reads a prompt's pictures runs as it comes
    // (DriverSessionManager::set_image_fitter), and the placement of an upload is left to the test.
    template <typename Pred>
    bool pump_reading(Pred&& pred, unsigned max_rounds = 48) {
        return pump_until([&] {
            if (server_.server_sync()->uploads_awaited() == 0 && server_.running_async_job_count() != 0 &&
                server_.async_jobs().run_next_manual_work()) (void)server_.drain_async_completions();
            return pred();
        }, max_rounds);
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
        require(shell.focused_composer_session() == t.session_id, "selected tab composer owns focus");
    }

    void type_and_submit(const window::TabState& t, std::string_view prompt) {
        namespace ci = nexus::core::interface;
        auto& shell = window_.shell();
        select(t);
        ci::Input text;
        text.kind = ci::InputKind::text;
        text.text = std::string(prompt);
        window_.route_input(text);
        require(shell.draft_for_session(t.session_id).text == prompt, "typed text reached draft");
        ci::Input enter;
        enter.kind = ci::InputKind::key_down;
        enter.key_sym = 13;
        send_with_enter(window_, enter);
        // Wait for each write (through the test hook) before each round, rather than on how fast eight rounds run.
        for (int round = 0; round < 8 && window_.window_sync()->pending_command_count() != 0; ++round) {
            require(window_.flush_composer_checkpoint_for_test().ok(), "composer checkpoint written");
            pump(1);
        }
        pump();
        require(shell.draft_for_session(t.session_id).text.empty(), "accepted command cleared draft");
    }

    std::uint64_t selected_session() const {
        return window_.shell().focused_composer_session();
    }

    const window::SessionTranscript* transcript(std::uint64_t id) const {
        return window_.shell().find_transcript_for_session(id);
    }

    window::WindowShell& shell() { return window_.shell(); }
    const window::WindowShell& shell() const { return window_.shell(); }
    engine::UnifiedWindowEngine& window() { return window_; }
    sync::WindowSync* window_sync() { return window_.window_sync(); }
    void verify_render_clean() {
        const auto frame = window_.shell().render_active_frame(++frame_, window_.window_sync());
        require(!frame.arena_overflow, "render_active_frame must not overflow arena");
        require(!frame.locked, "render_active_frame must not be locked");
        require(!frame.content_blanked, "render_active_frame must not blank content");
        require(frame.node_count > 0u, "render_active_frame produced layout nodes");
        require(frame.cmd_count > 0u, "render_active_frame produced draw commands");
    }

private:
    engine::UnifiedServerEngine& server_;
    sync::MemoryChannelPair link_;
    engine::UnifiedWindowEngine window_;
    std::vector<std::uint8_t> rgba_;
    std::uint64_t frame_ = 0;
};

}  // namespace nexus::app::test

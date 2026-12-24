#include "app/engine/engine.h"
#include "claude_token_fixture.h"
#include "desktop_send.h"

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
#include <optional>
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

constexpr char kAlphaPrompt[] = "Alpha turn: transition cursor idle -> busy -> idle.";
constexpr char kAlphaPartial[] = "Alpha streaming ";
constexpr char kAlphaSuffix[] = "complete.";
constexpr char kAlphaAnswer[] = "Alpha streaming complete.";

constexpr char kBetaPrompt[] = "Beta turn: transition cursor busy -> down on exit 137.";
constexpr char kBetaPartial[] = "Beta before exit ";

void require(bool ok, const char* message) {
    if (!ok) throw std::runtime_error(message);
}

class Scratch {
public:
    Scratch() {
#ifndef _WIN32
        std::string tmpl = (fs::temp_directory_path() / "nexus-cur-meter-XXXXXX").string();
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
            auto candidate = base / ("nexus-cur-meter-" + std::to_string(attempt));
            if (fs::create_directory(candidate)) {
                path = std::move(candidate);
                return;
            }
        }
        throw std::runtime_error("cannot create cursor-meter scratch directory");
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

    void inject_exit(const std::string& seat, int exit_code) {
        auto it = handles_.find(seat);
        require(it != handles_.end() && it->second != nullptr, "target mock driver is not alive for exit");
        it->second->exited = true;
        it->second->exit_status = exit_code;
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
            if (exited) return drivers::Status::failed("mock driver already exited");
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
            eof_out = exited && lines_out.empty();
            return drivers::Status::ok();
        }

        drivers::ProcessExit poll_exit() override {
            drivers::ProcessExit ex;
            ex.exited = exited;
            if (exited) ex.status = exit_status;
            return ex;
        }

        drivers::Status terminate(bool force = false) override {
            (void)force;
            exited = true;
            if (!exit_status.has_value()) exit_status = 0;
            return drivers::Status::ok();
        }

        std::int64_t pid() const override { return pid_; }

        std::vector<std::string> stdout_lines;
        bool exited = false;
        std::optional<int> exit_status;

    private:
        PerSessionMockHost& host_;
        std::string seat_;
        std::int64_t pid_;
    };

    ReplyFn on_write_;
    std::int64_t next_pid_ = 9100;
    std::vector<drivers::HarnessLaunchSpec> spawned_;
    std::map<std::string, Handle*> handles_;
};

class Desktop {
public:
    Desktop(engine::UnifiedServerEngine& server, const engine::EngineConfig& config)
        : server_(server), window_(config) {
        sync::ServerOptions options;
        options.expose_kind = [](std::string_view kind) {
            return kind == "roster" || kind == sync::kKindSessionCursor ||
                   kind == sync::kKindSessionMeter || kind == sync::kKindSessionAgents ||
                   kind == sync::kKindSessionStatus || kind == sync::kKindSessionTranscript ||
                   kind == sync::kKindSessionPromptQueue;
        };
        require(server_.start_sync_channel(link_.server_side(), std::move(options)).ok(),
                "start local WindowSync server");
        require(window_.open(&link_.window_side()).ok(), "open desktop window engine");
        pump();
        require(window_.window_sync()->ready(), "desktop WindowSync became ready");
    }
    ~Desktop() { server_.stop_sync_channel(); }

    void render_once() {
        require(window_.render_surface_rgba("scripts/sprint/dashboard.star", "build_sprint_dashboard",
                                            "", ++frame_, 640, 360, rgba_, 1.0f, nullptr, true).ok(),
                "render desktop frame");
    }

    void pump() {
        for (unsigned round = 0; round < 8; ++round) {
            server_.pump_sync();
            render_once();
        }
    }

    template <typename Pred>
    bool pump_until(Pred&& pred, unsigned max_rounds = 48) {
        for (unsigned round = 0; round < max_rounds; ++round) {
            if (pred()) return true;
            server_.pump_sync();
            render_once();
        }
        return pred();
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

    void type_and_submit(const window::TabState& t, std::string_view prompt) {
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
        nexus::app::test::send_with_enter(window_, enter);
        require(pump_until([&] { return window_.shell().draft_for_session(t.session_id).text.empty(); }),
                "accepted prompt cleared selected session draft");
    }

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

void test_cursor_meter_and_error_transitions(const char* repo_root) {
    Scratch state;
    const auto config_dir = state.path / "nexus-config";
    fs::create_directory(config_dir);
    write_fixture(config_dir / "accounts.json",
                  R"({"version":3,"owner":"pat","accounts":[{"name":"fixture","provider":"claude","billing":"subscription"}]})");
    write_fixture(config_dir / "ais.json",
                  R"({"version":2,"ais":[{"name":"alpha","accounts":["fixture"],"admin":true},{"name":"beta","accounts":["fixture"],"admin":true}]})");
    const auto binary = (state.path.root_path() / "fixture/bin/claude").generic_string();
    write_fixture(config_dir / "driver-launch.json",
                  R"({"version":1,"binaries":{"claude":")" + binary + R"("}})");
    nexus::app::test::store_claude_fixture_tokens(config_dir);

    unsigned alpha_sends = 0;
    unsigned beta_sends = 0;
    PerSessionMockHost host([&](const std::string& seat, std::string_view line) -> std::vector<std::string> {
        if (seat == "alpha" && line.find(kAlphaPrompt) != std::string_view::npos) {
            ++alpha_sends;
            return {
                R"({"type":"stream_event","parent_tool_use_id":null,"event":{"type":"message_start","message":{"id":"cm-alpha"}}})",
                std::string(R"({"type":"stream_event","parent_tool_use_id":null,"event":{"type":"content_block_delta","index":0,"delta":{"type":"text_delta","text":")") + kAlphaPartial + R"("}}})",
            };
        }
        if (seat == "beta" && line.find(kBetaPrompt) != std::string_view::npos) {
            ++beta_sends;
            return {
                R"({"type":"stream_event","parent_tool_use_id":null,"event":{"type":"message_start","message":{"id":"cm-beta"}}})",
                std::string(R"({"type":"stream_event","parent_tool_use_id":null,"event":{"type":"content_block_delta","index":0,"delta":{"type":"text_delta","text":")") + kBetaPartial + R"("}}})",
            };
        }
        return {};
    });

    bus::ManualClock clock;
    engine::EngineConfig config;
    config.state_dir = state.path.string();
    config.game_dir = repo_root;
    config.day1_bridge_nova_clis = false;
    config.server_guid = "0193a6f2-4c1e-7d3b-9a52-61f0c8e2b7ff";
    config.clock_override = &clock;
    config.driver_process_host_override = &host;
    config.local_roster_window = true;

    std::uint64_t alpha_id = 0;
    std::uint64_t beta_id = 0;
    std::uint64_t anim_step = 1;
    {
        engine::UnifiedServerEngine server(config);
        const auto opening = server.open();
        if (!opening.ok()) throw std::runtime_error("fresh server: " + opening.what);
        Desktop desktop(server, config);

        const auto alpha = desktop.tab("alpha");
        const auto beta = desktop.tab("beta");
        alpha_id = alpha.session_id;
        beta_id = beta.session_id;
        const std::string alpha_sid = std::to_string(alpha_id);
        const std::string beta_sid = std::to_string(beta_id);
        require(alpha_id != 0 && beta_id != 0 && alpha_id != beta_id,
                "alpha and beta have distinct primary sessions");

        // 1. Initial idle state on both alpha and beta.
        desktop.select(alpha);
        require(desktop.pump_until([&] {
                    const auto a_cs = desktop.shell().cursor_for_session(alpha_id).state().cursor_state;
                    const auto b_cs = desktop.shell().cursor_for_session(beta_id).state().cursor_state;
                    return a_cs == sync::CursorState::Idle && b_cs == sync::CursorState::Idle;
                }),
                "both alpha and beta start in CursorState::Idle");
        const auto idle_frame = desktop.shell().render_active_frame(anim_step++);
        require(!idle_frame.arena_overflow && idle_frame.cmd_count > 0 && idle_frame.node_count > 0, "initial idle render_active_frame succeeded");

        // 2. Submit prompt on alpha -> alpha transitions to Busy while beta stays Idle; complete -> Idle.
        desktop.type_and_submit(alpha, kAlphaPrompt);
        require(desktop.pump_until([&] {
                    const auto* st = desktop.transcript(alpha_id);
                    const auto a_state = desktop.shell().cursor_for_session(alpha_id).state();
                    const auto b_state = desktop.shell().cursor_for_session(beta_id).state();
                    return alpha_sends == 1 && st && st->streaming_text().find("Alpha ") != std::string::npos &&
                           a_state.cursor_state == sync::CursorState::Busy &&
                           a_state.look == sync::CursorLook::Pulse &&
                           b_state.cursor_state == sync::CursorState::Idle;
                }),
                "alpha entered Busy/Pulse cursor state while beta remained Idle");
        const auto busy_frame = desktop.shell().render_active_frame(anim_step++);
        require(!busy_frame.arena_overflow && busy_frame.cmd_count > 0 && busy_frame.node_count > 0, "busy render_active_frame succeeded");

        host.enqueue_stdout("alpha", std::string(R"({"type":"stream_event","parent_tool_use_id":null,"event":{"type":"content_block_delta","index":0,"delta":{"type":"text_delta","text":")") + kAlphaSuffix + R"("}}})");
        host.enqueue_stdout("alpha", R"({"type":"stream_event","parent_tool_use_id":null,"event":{"type":"content_block_stop","index":0}})");
        host.enqueue_stdout("alpha", R"({"type":"stream_event","parent_tool_use_id":null,"event":{"type":"message_stop"}})");
        host.enqueue_stdout("alpha", std::string(R"({"type":"result","subtype":"success","is_error":false,"total_cost_usd":0.01,"context_used":165,"context_window":200000,"usage":{"input_tokens":120,"output_tokens":45},"result":")") + kAlphaAnswer + R"("})");

        require(desktop.pump_until([&] {
                    const auto* st = desktop.transcript(alpha_id);
                    const auto a_state = desktop.shell().cursor_for_session(alpha_id).state();
                    return st && st->streaming_text().empty() && st->committed_entries().size() == 2 &&
                           st->committed_entries()[0].text == kAlphaPrompt &&
                           st->committed_entries()[1].text == kAlphaAnswer &&
                           a_state.cursor_state == sync::CursorState::Idle;
                }),
                "alpha returned to CursorState::Idle after turn completion");
        const auto post_alpha_frame = desktop.shell().render_active_frame(anim_step++);
        require(!post_alpha_frame.arena_overflow && post_alpha_frame.cmd_count > 0 && post_alpha_frame.node_count > 0, "post-completion render_active_frame succeeded");

        // 3. Trigger driver exit 137 on beta -> beta enters Down/Red + error banner while alpha stays healthy/Idle.
        desktop.type_and_submit(beta, kBetaPrompt);
        require(desktop.pump_until([&] {
                    const auto* st = desktop.transcript(beta_id);
                    const auto b_state = desktop.shell().cursor_for_session(beta_id).state();
                    return beta_sends == 1 && st && st->streaming_text().find("Beta ") != std::string::npos &&
                           b_state.cursor_state == sync::CursorState::Busy;
                }),
                "beta entered Busy state before injected exit");

        host.inject_exit("beta", 137);
        require(desktop.pump_until([&] {
                    const auto b_state = desktop.shell().cursor_for_session(beta_id).state();
                    const auto* b_status = desktop.shell().session_status_for(beta_id);
                    return b_state.cursor_state == sync::CursorState::Down &&
                           b_state.look == sync::CursorLook::Red &&
                           b_status != nullptr && b_status->driver_down &&
                           b_status->has_terminal_error && b_status->last_exit_status == 137;
                }),
                "beta transitioned to CursorState::Down/Red with terminal error status (exit 137)");
        const auto beta_banner = desktop.shell().active_session_status_banner();
        require(beta_banner.has_value() && beta_banner->active && !beta_banner->summary.empty(),
                "beta exposes active error banner after driver exit");
        const auto down_frame = desktop.shell().render_active_frame(anim_step++);
        require(!down_frame.arena_overflow && down_frame.cmd_count > 0 && down_frame.node_count > 0, "error-state render_active_frame succeeded");

        // Alpha remained healthy/Idle with zero bleed from beta's crash.
        const auto a_after = desktop.shell().cursor_for_session(alpha_id).state();
        const auto* a_status = desktop.shell().session_status_for(alpha_id);
        require(a_after.cursor_state == sync::CursorState::Idle &&
                    (!a_status || (!a_status->driver_down && !a_status->has_terminal_error)),
                "alpha stayed healthy and Idle after beta exited");
    }

    // 4. Reopen server + desktop window: transcripts & status survive with zero replay.
    {
        engine::UnifiedServerEngine server(config);
        const auto opening = server.open();
        if (!opening.ok()) throw std::runtime_error("reopened server: " + opening.what);
        Desktop desktop(server, config);

        const auto alpha = desktop.tab("alpha");
        const auto beta = desktop.tab("beta");
        require(alpha.session_id == alpha_id && beta.session_id == beta_id,
                "reopened roster retained alpha and beta session identities");

        desktop.select(alpha);
        require(desktop.pump_until([&] {
                    const auto* st = desktop.transcript(alpha_id);
                    const auto* a_status = desktop.shell().session_status_for(alpha_id);
                    const auto* a_drv = server.drivers().session(std::to_string(alpha_id));
                    return st && st->streaming_text().empty() && st->committed_entries().size() == 2 &&
                           st->committed_entries()[0].text == kAlphaPrompt &&
                           st->committed_entries()[1].text == kAlphaAnswer &&
                           a_drv && !a_drv->last_turn_errored &&
                           (!a_status || !a_status->has_terminal_error);
                }),
                "reopened alpha retained completed transcript and non-errored status");

        desktop.select(beta);
        require(desktop.pump_until([&] {
                    const auto b_state = desktop.shell().cursor_for_session(beta_id).state();
                    const auto* b_status = desktop.shell().session_status_for(beta_id);
                    return b_state.cursor_state == sync::CursorState::Down &&
                           b_status != nullptr && b_status->driver_down &&
                           b_status->has_terminal_error && b_status->last_exit_status == 137;
                }),
                "reopened beta retained Down cursor state and terminal error status");

        const auto* beta_drv = server.drivers().session(std::to_string(beta_id));
        require(beta_drv && beta_drv->open_turn == 0 && beta_drv->last_turn_errored &&
                    beta_drv->last_exit_status == 137,
                "reopened driver store preserved beta terminal error");
        require(alpha_sends == 1 && beta_sends == 1 && host.spawned_specs().size() == 2,
                "reopen did not replay alpha or beta prompts");
    }
}

}  // namespace

int main(int argc, char** argv) {
    try {
        require(argc == 2, "expected the Nexus source root");
        test_cursor_meter_and_error_transitions(argv[1]);
        std::cout << "desktop cursor, meter and error transitions: 4/4 phases passed\n";
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
}

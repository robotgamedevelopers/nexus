#include "app/engine/engine.h"
#include "claude_token_fixture.h"
#include "desktop_send.h"
#include "desktop_stream_wait.h"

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

constexpr char kAlphaDraft[] = "Draft for alpha: survive tab switch then crash.";
constexpr char kAlphaPartial[] = "Alpha partial before exit: ";
constexpr char kAlphaRecoveryPrompt[] = "Alpha recovery turn after reopen.";
constexpr char kAlphaRecoveryAnswer[] = "Alpha recovered cleanly.";

constexpr char kBetaPrompt[] = "Beta turn while alpha holds an unsent draft.";
constexpr char kBetaAnswer[] = "Beta completed cleanly.";

void require(bool ok, const char* message) {
    if (!ok) throw std::runtime_error(message);
}

class Scratch {
public:
    Scratch() {
#ifndef _WIN32
        std::string tmpl = (fs::temp_directory_path() / "nexus-err-recov-XXXXXX").string();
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
            auto candidate = base / ("nexus-err-recov-" + std::to_string(attempt));
            if (fs::create_directory(candidate)) {
                path = std::move(candidate);
                return;
            }
        }
        throw std::runtime_error("cannot create error-recovery scratch directory");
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
    std::int64_t next_pid_ = 5200;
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

    template <class Done>
    bool pump_until(Done&& done, unsigned rounds = 48) {
        for (unsigned i = 0; i < rounds; ++i) {
            if (done()) return true;
            pump();
        }
        return done();
    }
    void pump() {
        for (unsigned round = 0; round < 8; ++round) {
            server_.pump_sync();
            require(window_.render_surface_rgba("scripts/sprint/dashboard.star", "build_sprint_dashboard",
                                                "", ++frame_, 640, 360, rgba_, 1.0f, nullptr, true).ok(),
                    "render desktop frame");
        }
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

    void type_only(const window::TabState& t, std::string_view text_to_type) {
        select(t);
        ci::Input text;
        text.kind = ci::InputKind::text;
        text.text = std::string(text_to_type);
        window_.route_input(text);
        require(window_.shell().draft_for_session(t.session_id).text == text_to_type,
                "typed text reached selected session draft");
    }

    void submit_current_draft(const window::TabState& t) {
        ci::Input enter;
        enter.kind = ci::InputKind::key_down;
        enter.key_sym = 13;
        nexus::app::test::send_with_enter(window_, enter);
        pump();
        require(window_.shell().draft_for_session(t.session_id).text.empty(),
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

void test_error_recovery_and_draft_preservation(const char* repo_root) {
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
    unsigned alpha_recovery_sends = 0;
    unsigned alpha_go_ons = 0;
    unsigned beta_sends = 0;
    PerSessionMockHost host([&](const std::string& seat, std::string_view line) -> std::vector<std::string> {
        if (seat == "alpha" && line.find(kAlphaDraft) != std::string_view::npos) {
            ++alpha_sends;
            return {
                R"({"type":"stream_event","parent_tool_use_id":null,"event":{"type":"message_start","message":{"id":"alpha-crash-msg"}}})",
                std::string(R"({"type":"stream_event","parent_tool_use_id":null,"event":{"type":"content_block_delta","index":0,"delta":{"type":"text_delta","text":")") + kAlphaPartial + R"("}}})",
            };
        }
        if (seat == "alpha" && line.find("The session was interrupted. Please continue") != std::string_view::npos) {
            ++alpha_go_ons;
            return {R"({"type":"result","subtype":"success","is_error":false,"result":"ok"})"};
        }
        if (seat == "alpha" && line.find(kAlphaRecoveryPrompt) != std::string_view::npos) {
            ++alpha_recovery_sends;
            return {
                R"({"type":"stream_event","parent_tool_use_id":null,"event":{"type":"message_start","message":{"id":"alpha-recov-msg"}}})",
                std::string(R"({"type":"stream_event","parent_tool_use_id":null,"event":{"type":"content_block_delta","index":0,"delta":{"type":"text_delta","text":")") + kAlphaRecoveryAnswer + R"("}}})",
                R"({"type":"stream_event","parent_tool_use_id":null,"event":{"type":"content_block_stop","index":0}})",
                R"({"type":"stream_event","parent_tool_use_id":null,"event":{"type":"message_stop"}})",
                std::string(R"({"type":"result","subtype":"success","is_error":false,"result":")") + kAlphaRecoveryAnswer + R"("})",
            };
        }
        if (seat == "beta" && line.find(kBetaPrompt) != std::string_view::npos) {
            ++beta_sends;
            return {
                R"({"type":"stream_event","parent_tool_use_id":null,"event":{"type":"message_start","message":{"id":"beta-msg"}}})",
                std::string(R"({"type":"stream_event","parent_tool_use_id":null,"event":{"type":"content_block_delta","index":0,"delta":{"type":"text_delta","text":")") + kBetaAnswer + R"("}}})",
                R"({"type":"stream_event","parent_tool_use_id":null,"event":{"type":"content_block_stop","index":0}})",
                R"({"type":"stream_event","parent_tool_use_id":null,"event":{"type":"message_stop"}})",
                std::string(R"({"type":"result","subtype":"success","is_error":false,"result":")") + kBetaAnswer + R"("})",
            };
        }
        return {};
    });

    bus::ManualClock clock;
    engine::EngineConfig config;
    config.state_dir = state.path.string();
    config.game_dir = repo_root;
    config.day1_bridge_nova_clis = false;
    config.server_guid = "0193a6f2-4c1e-7d3b-9a52-61f0c8e2b7bb";
    config.clock_override = &clock;
    config.driver_process_host_override = &host;
    config.local_roster_window = true;

    std::uint64_t alpha_id = 0;
    std::uint64_t beta_id = 0;
    {
        engine::UnifiedServerEngine server(config);
        const auto opening = server.open();
        if (!opening.ok()) throw std::runtime_error("fresh server: " + opening.what);
        {
            Desktop desktop(server, config);
            const auto alpha = desktop.tab("alpha");
            const auto beta = desktop.tab("beta");
            alpha_id = alpha.session_id;
            beta_id = beta.session_id;
            require(alpha_id != 0 && beta_id != 0 && alpha_id != beta_id,
                    "alpha and beta have distinct primary sessions");

            // 1. Unsent draft preservation across tab switch.
            desktop.type_only(alpha, kAlphaDraft);
            require(alpha_sends == 0 && host.spawned_specs().empty(),
                    "typing draft did not submit or spawn alpha");

            desktop.select(beta);
            require(desktop.shell().draft_for_session(beta_id).text.empty(),
                    "beta composer starts empty when alpha holds an unsent draft");
            desktop.type_only(beta, kBetaPrompt);
            desktop.submit_current_draft(beta);
            require(beta_sends == 1 && alpha_sends == 0 && host.spawned_specs().size() == 1,
                    "submitting beta did not send alpha draft");
            const auto* beta_view = desktop.transcript(beta_id);
            require(beta_view && beta_view->streaming_text().empty() &&
                        beta_view->committed_entries().size() == 2 &&
                        beta_view->committed_entries()[0].text == kBetaPrompt &&
                        beta_view->committed_entries()[1].text == kBetaAnswer,
                    "beta completed cleanly while alpha held unsent draft");

            desktop.select(alpha);
            require(desktop.shell().draft_for_session(alpha_id).text == kAlphaDraft,
                    "alpha unsent draft survived tab switch and beta turn");
            require(alpha_sends == 0, "switching back to alpha did not send draft");

            // 2. Submit alpha's preserved draft, then inject mid-turn driver exit (137).
            desktop.submit_current_draft(alpha);
            require(alpha_sends == 1 && host.spawned_specs().size() == 2,
                    "submitting preserved alpha draft spawned alpha driver once");
            const auto* alpha_stream = nexus::app::test::wait_for_stream(desktop, alpha_id);
            require(alpha_stream && nexus::app::test::is_visible_stream_prefix(alpha_stream->streaming_text(), kAlphaPartial),
                    "alpha showed partial streaming text before exit");
            const auto* alpha_open = server.drivers().session(std::to_string(alpha_id));
            require(alpha_open && alpha_open->open_turn == 1 && alpha_open->driver_alive,
                    "alpha turn is open before injected exit");

            host.inject_exit("alpha", 137);
            desktop.pump();

            const auto* alpha_after_exit = server.drivers().session(std::to_string(alpha_id));
            require(alpha_after_exit && alpha_after_exit->open_turn == 0 &&
                        !alpha_after_exit->driver_alive && alpha_after_exit->driver_down &&
                        alpha_after_exit->last_turn_errored &&
                        alpha_after_exit->last_exit_status == 137,
                    "driver store recorded mid-turn exit 137 as closed terminal error");

            const auto* alpha_status = desktop.shell().session_status_for(alpha_id);
            require(alpha_status != nullptr && alpha_status->driver_down &&
                        alpha_status->has_terminal_error &&
                        alpha_status->last_exit_status == 137,
                    "WindowShell received alpha driver_down + terminal error status (exit 137)");
            const auto banner = desktop.shell().active_session_status_banner();
            require(banner.has_value() && banner->active && !banner->summary.empty(),
                    "WindowShell exposes visible error banner for crashed alpha session");

            const auto* beta_status = desktop.shell().session_status_for(beta_id);
            require(!beta_status || (!beta_status->driver_down && !beta_status->has_terminal_error),
                    "alpha driver exit did not bleed error status onto beta");

            // Repeated pumps must not replay the failed prompt.
            desktop.pump();
            desktop.pump();
            require(alpha_sends == 1 && host.spawned_specs().size() == 2,
                    "repeated ticks did not replay crashed alpha prompt");
        }

        // Reconnect a fresh window to the live server: still zero replay and error stays visible.
        {
            Desktop reconnected(server, config);
            const auto alpha = reconnected.tab("alpha");
            reconnected.select(alpha);
            const auto* alpha_status = reconnected.shell().session_status_for(alpha_id);
            require(alpha_status != nullptr && alpha_status->driver_down &&
                        alpha_status->has_terminal_error &&
                        alpha_status->last_exit_status == 137,
                    "reconnected window still observes alpha terminal error status");
            require(alpha_sends == 1 && host.spawned_specs().size() == 2,
                    "window reconnect did not replay crashed alpha prompt");
        }
    }

    // 3. Reopen server + desktop window on the same state_dir, verify no replay, then run recovery turn.
    {
        engine::UnifiedServerEngine server(config);
        const auto opening = server.open();
        if (!opening.ok()) throw std::runtime_error("reopened server: " + opening.what);
        Desktop desktop(server, config);

        const auto alpha = desktop.tab("alpha");
        const auto beta = desktop.tab("beta");
        require(alpha.session_id == alpha_id && beta.session_id == beta_id,
                "reopened roster retained alpha and beta session identities");
        // The cut turn is told to go on by itself (v1 supervisor.cpp:171-192), on a fresh driver; nothing is replayed.
        require(desktop.pump_until([&] {
                    (void)server.tick_bus();
                    const auto* drv = server.drivers().session(std::to_string(alpha_id));
                    return alpha_go_ons == 1 && drv && drv->open_turn == 0 && drv->queue.empty();
                }),
                "the reopened server told alpha to go on");
        require(alpha_sends == 1 && beta_sends == 1 && host.spawned_specs().size() == 3,
                "server reopen did not replay crashed alpha prompt or beta prompt");

        // Beta's earlier completed turn survived reopen intact.
        desktop.select(beta);
        const auto* beta_view = desktop.transcript(beta_id);
        require(beta_view && beta_view->streaming_text().empty() &&
                    beta_view->committed_entries().size() == 2 &&
                    beta_view->committed_entries()[0].text == kBetaPrompt &&
                    beta_view->committed_entries()[1].text == kBetaAnswer,
                "beta completed transcript survived reopen");

        // The turn it went on with cleared alpha's error.
        desktop.select(alpha);
        const auto* alpha_reopen_drv = server.drivers().session(std::to_string(alpha_id));
        require(alpha_reopen_drv && alpha_reopen_drv->open_turn == 0 &&
                    !alpha_reopen_drv->last_turn_errored && !alpha_reopen_drv->driver_down,
                "alpha went on and its terminal error is cleared");

        // Submit a turn on alpha: it completes cleanly on the driver that went on.
        desktop.type_only(alpha, kAlphaRecoveryPrompt);
        desktop.submit_current_draft(alpha);
        require(alpha_recovery_sends == 1 && alpha_sends == 1 && host.spawned_specs().size() == 3,
                "the person's turn started no further driver and replayed nothing");

        const auto* alpha_recovered_drv = server.drivers().session(std::to_string(alpha_id));
        require(alpha_recovered_drv && alpha_recovered_drv->open_turn == 0 &&
                    alpha_recovered_drv->driver_alive && !alpha_recovered_drv->driver_down &&
                    !alpha_recovered_drv->last_turn_errored,
                "recovery turn cleared alpha terminal error and driver_down state");

        const auto* alpha_recovered_status = desktop.shell().session_status_for(alpha_id);
        require(alpha_recovered_status != nullptr && !alpha_recovered_status->driver_down &&
                    !alpha_recovered_status->has_terminal_error &&
                    alpha_recovered_status->driver_alive,
                "WindowShell cleared alpha error status after recovery turn");

        const auto* alpha_view = desktop.transcript(alpha_id);
        require(alpha_view && alpha_view->streaming_text().empty() &&
                    alpha_view->committed_entries().size() >= 2 &&
                    alpha_view->committed_entries()[alpha_view->committed_entries().size() - 2].text == kAlphaRecoveryPrompt &&
                    alpha_view->committed_entries().back().text == kAlphaRecoveryAnswer,
                "recovered alpha transcript ends with recovery prompt and clean answer");
    }
}

}  // namespace

int main(int argc, char** argv) {
    try {
        require(argc == 2, "expected the Nexus source root");
        test_error_recovery_and_draft_preservation(argv[1]);
        std::cout << "desktop error recovery and draft preservation: 3/3 scenarios passed\n";
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
}

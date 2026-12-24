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

constexpr char kAlphaPrompt[] = "Alpha question: keep streaming while I switch.";
constexpr char kAlphaPrefix[] = "Alpha partial: ";
constexpr char kAlphaSuffix[] = "finished in background.";
constexpr char kAlphaAnswer[] = "Alpha partial: finished in background.";

constexpr char kBetaPrompt[] = "Beta question: answer before alpha finishes.";
constexpr char kBetaPrefix[] = "Beta reply: ";
constexpr char kBetaSuffix[] = "done.";
constexpr char kBetaAnswer[] = "Beta reply: done.";

void require(bool ok, const char* message) {
    if (!ok) throw std::runtime_error(message);
}

class Scratch {
public:
    Scratch() {
#ifndef _WIN32
        std::string tmpl = (fs::temp_directory_path() / "nexus-two-session-XXXXXX").string();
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
            auto candidate = base / ("nexus-two-session-" + std::to_string(attempt));
            if (fs::create_directory(candidate)) {
                path = std::move(candidate);
                return;
            }
        }
        throw std::runtime_error("cannot create two-session scratch directory");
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

// Per-session deterministic in-memory ProcessHost so alpha and beta drivers can receive
// independent stdout events in arbitrary interleaving without touching any OS processes.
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
    std::int64_t next_pid_ = 4100;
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

    void type_and_submit(const window::TabState& t, std::string_view prompt) {
        auto& shell = window_.shell();
        select(t);
        ci::Input text;
        text.kind = ci::InputKind::text;
        text.text = std::string(prompt);
        window_.route_input(text);
        require(shell.draft_for_session(t.session_id).text == prompt,
                "typed text reached selected session draft");
        ci::Input enter;
        enter.kind = ci::InputKind::key_down;
        enter.key_sym = 13;
        nexus::app::test::send_with_enter(window_, enter);
        pump();
        require(shell.draft_for_session(t.session_id).text.empty(),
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

void require_completed(const Desktop& desktop, std::uint64_t id,
                       std::string_view expected_prompt, std::string_view expected_answer,
                       const char* label) {
    const auto* view = desktop.transcript(id);
    require(view && view->streaming_text().empty(), label);
    const auto& entries = view->committed_entries();
    require(entries.size() == 2 && entries[0].kind == window::TranscriptEntryKind::Person &&
                entries[0].text == expected_prompt &&
                entries[1].kind == window::TranscriptEntryKind::Ai && entries[1].closed &&
                entries[1].text == expected_answer,
            label);
}

void test_two_session_switch_before_completion(const char* repo_root) {
    Scratch state;
    const auto config_dir = state.path / "nexus-config";
    fs::create_directory(config_dir);
    write_fixture(config_dir / "accounts.json",
                  R"({"version":3,"owner":"pat","accounts":[{"name":"fixture","provider":"claude","billing":"subscription"}]})");
    // Both seats admin so neither requires a platform wall wrapper in the pure-mock fixture.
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
                R"({"type":"stream_event","parent_tool_use_id":null,"event":{"type":"message_start","message":{"id":"alpha-msg-1"}}})",
                R"({"type":"stream_event","parent_tool_use_id":null,"event":{"type":"content_block_delta","index":0,"delta":{"type":"text_delta","text":"Alpha partial: "}}})",
            };
        }
        if (seat == "beta" && line.find(kBetaPrompt) != std::string_view::npos) {
            ++beta_sends;
            return {
                R"({"type":"stream_event","parent_tool_use_id":null,"event":{"type":"message_start","message":{"id":"beta-msg-1"}}})",
                R"({"type":"stream_event","parent_tool_use_id":null,"event":{"type":"content_block_delta","index":0,"delta":{"type":"text_delta","text":"Beta reply: "}}})",
            };
        }
        return {};
    });

    bus::ManualClock clock;
    engine::EngineConfig config;
    config.state_dir = state.path.string();
    config.game_dir = repo_root;
    config.day1_bridge_nova_clis = false;
    config.server_guid = "0193a6f2-4c1e-7d3b-9a52-61f0c8e2b7aa";
    config.clock_override = &clock;
    config.driver_process_host_override = &host;
    config.local_roster_window = true;

    std::uint64_t alpha_id = 0;
    std::uint64_t beta_id = 0;
    {
        engine::UnifiedServerEngine server(config);
        const auto opening = server.open();
        if (!opening.ok()) throw std::runtime_error("fresh server: " + opening.what);
        Desktop desktop(server, config);

        const auto alpha = desktop.tab("alpha");
        const auto beta = desktop.tab("beta");
        alpha_id = alpha.session_id;
        beta_id = beta.session_id;
        require(alpha_id != 0 && beta_id != 0 && alpha_id != beta_id,
                "alpha and beta have distinct primary sessions");
        require(host.spawned_specs().empty(), "fresh roster spawns zero drivers before prompt");

        // 1. Select alpha, submit prompt, and observe partial streaming while turn remains open.
        desktop.type_and_submit(alpha, kAlphaPrompt);
        require(alpha_sends == 1 && beta_sends == 0 && host.spawned_specs().size() == 1,
                "alpha prompt spawned only alpha driver");
        require(host.spawned_specs().back().cwd == (state.path / "work/alpha").string(),
                "first launch belongs to alpha");
        const auto* alpha_stream = nexus::app::test::wait_for_stream(desktop, alpha_id);
        require(alpha_stream && nexus::app::test::is_visible_stream_prefix(alpha_stream->streaming_text(), kAlphaPrefix),
                "alpha displays partial streaming text while open");
        const auto* alpha_drv_open = server.drivers().session(std::to_string(alpha_id));
        require(alpha_drv_open && alpha_drv_open->open_turn == 1,
                "alpha turn is still open before switching tabs");
        const auto* beta_empty = desktop.transcript(beta_id);
        require(!beta_empty || (beta_empty->committed_entries().empty() && beta_empty->streaming_text().empty()),
                "beta transcript stayed empty while alpha streamed");

        // 2. Before alpha finishes, switch to beta, confirm focus shifts, and submit on beta.
        desktop.type_and_submit(beta, kBetaPrompt);
        require(alpha_sends == 1 && beta_sends == 1 && host.spawned_specs().size() == 2,
                "beta prompt spawned beta driver without replaying alpha");
        require(host.spawned_specs().back().cwd == (state.path / "work/beta").string(),
                "second launch belongs to beta");
        const auto* beta_stream = nexus::app::test::wait_for_stream(desktop, beta_id);
        require(beta_stream && nexus::app::test::is_visible_stream_prefix(beta_stream->streaming_text(), kBetaPrefix),
                "beta displays its own partial streaming text");
        // Alpha must still hold its own partial streaming text with zero bleed from beta.
        const auto* alpha_still_open = desktop.transcript(alpha_id);
        require(alpha_still_open && nexus::app::test::is_visible_stream_prefix(alpha_still_open->streaming_text(), kAlphaPrefix),
                "alpha partial stream remained isolated when beta started streaming");

        // 3. Complete beta first while alpha is still open.
        host.enqueue_stdout("beta", std::string(R"({"type":"stream_event","parent_tool_use_id":null,"event":{"type":"content_block_delta","index":0,"delta":{"type":"text_delta","text":")") + kBetaSuffix + R"("}}})");
        host.enqueue_stdout("beta", R"({"type":"stream_event","parent_tool_use_id":null,"event":{"type":"content_block_stop","index":0}})");
        host.enqueue_stdout("beta", R"({"type":"stream_event","parent_tool_use_id":null,"event":{"type":"message_stop"}})");
        host.enqueue_stdout("beta", std::string(R"({"type":"result","subtype":"success","is_error":false,"result":")") + kBetaAnswer + R"("})");
        desktop.pump();

        require_completed(desktop, beta_id, kBetaPrompt, kBetaAnswer,
                          "beta completed cleanly while alpha remained open");
        const auto* alpha_before_bg_done = desktop.transcript(alpha_id);
        require(alpha_before_bg_done && nexus::app::test::is_visible_stream_prefix(alpha_before_bg_done->streaming_text(), kAlphaPrefix),
                "alpha stayed open after beta finished");
        require(desktop.shell().focused_composer_session() == beta_id,
                "focus stayed on beta after beta completed");

        // 4. Complete alpha in the background while still viewing beta.
        host.enqueue_stdout("alpha", std::string(R"({"type":"stream_event","parent_tool_use_id":null,"event":{"type":"content_block_delta","index":0,"delta":{"type":"text_delta","text":")") + kAlphaSuffix + R"("}}})");
        host.enqueue_stdout("alpha", R"({"type":"stream_event","parent_tool_use_id":null,"event":{"type":"content_block_stop","index":0}})");
        host.enqueue_stdout("alpha", R"({"type":"stream_event","parent_tool_use_id":null,"event":{"type":"message_stop"}})");
        host.enqueue_stdout("alpha", std::string(R"({"type":"result","subtype":"success","is_error":false,"result":")") + kAlphaAnswer + R"("})");
        desktop.pump();

        require(desktop.shell().focused_composer_session() == beta_id,
                "background alpha completion did not steal focus from beta");
        require_completed(desktop, beta_id, kBetaPrompt, kBetaAnswer,
                          "beta transcript remained intact after background alpha completion");
        require_completed(desktop, alpha_id, kAlphaPrompt, kAlphaAnswer,
                          "alpha completed cleanly in background with full partial+suffix text");

        // 5. Switch back to alpha and verify focus + exact completed transcript.
        desktop.select(alpha);
        require_completed(desktop, alpha_id, kAlphaPrompt, kAlphaAnswer,
                          "switching back to alpha shows exact completed transcript");
        require(desktop.shell().draft_for_session(alpha_id).text.empty() &&
                    desktop.shell().draft_for_session(beta_id).text.empty(),
                "both session drafts remain empty");
    }

    // 6. Reopen server and desktop window; verify both completed sessions survive without replay.
    {
        engine::UnifiedServerEngine server(config);
        const auto opening = server.open();
        if (!opening.ok()) throw std::runtime_error("reopened server: " + opening.what);
        Desktop desktop(server, config);

        const auto alpha = desktop.tab("alpha");
        const auto beta = desktop.tab("beta");
        require(alpha.session_id == alpha_id && beta.session_id == beta_id,
                "reopened roster retained both alpha and beta session identities");

        desktop.select(alpha);
        require_completed(desktop, alpha_id, kAlphaPrompt, kAlphaAnswer,
                          "reopened alpha transcript preserved");
        desktop.select(beta);
        require_completed(desktop, beta_id, kBetaPrompt, kBetaAnswer,
                          "reopened beta transcript preserved");

        const auto* alpha_durable = server.drivers().session(std::to_string(alpha_id));
        const auto* beta_durable = server.drivers().session(std::to_string(beta_id));
        require(alpha_durable && alpha_durable->open_turn == 0 && alpha_durable->next_turn == 2 &&
                    alpha_durable->transcript.size() == 2 &&
                    alpha_durable->transcript[0].text == kAlphaPrompt &&
                    alpha_durable->transcript[1].text == kAlphaAnswer,
                "reopened driver store retained alpha completed turn");
        require(beta_durable && beta_durable->open_turn == 0 && beta_durable->next_turn == 2 &&
                    beta_durable->transcript.size() == 2 &&
                    beta_durable->transcript[0].text == kBetaPrompt &&
                    beta_durable->transcript[1].text == kBetaAnswer,
                "reopened driver store retained beta completed turn");
        require(alpha_sends == 1 && beta_sends == 1 && host.spawned_specs().size() == 2,
                "reopen did not replay either alpha or beta prompt");
    }
}

}  // namespace

int main(int argc, char** argv) {
    try {
        require(argc == 2, "expected the Nexus source root");
        test_two_session_switch_before_completion(argv[1]);
        std::cout << "desktop two-session switch before completion: 6/6 phases passed\n";
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
}

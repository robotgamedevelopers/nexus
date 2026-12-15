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

constexpr char kTurn1Prompt[] = "Turn 1 before slash command suite.";
constexpr char kTurn1Partial[] = "Turn 1 partial ";
constexpr char kTurn1Suffix[] = "settled.";
constexpr char kTurn1Answer[] = "Turn 1 partial settled.";

// A path starting with '/' is NOT a slash command and must route as a normal prompt.
constexpr char kTurn2PathPrompt[] = "/tmp/example check after slash commands";
constexpr char kTurn2Partial[] = "Path prompt ";
constexpr char kTurn2Suffix[] = "answered.";
constexpr char kTurn2Answer[] = "Path prompt answered.";

void require(bool ok, const char* message) {
    if (!ok) throw std::runtime_error(message);
}

// Vault StreamRedactor may hold back a trailing non-whitespace token until a delimiter or flush.
bool is_visible_stream_prefix(std::string_view visible, std::string_view expected_prefix) {
    return !visible.empty() && expected_prefix.rfind(visible, 0) == 0;
}

class Scratch {
public:
    Scratch() {
#ifndef _WIN32
        std::string tmpl = (fs::temp_directory_path() / "nexus-slash-XXXXXX").string();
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
            auto candidate = base / ("nexus-slash-" + std::to_string(attempt));
            if (fs::create_directory(candidate)) {
                path = std::move(candidate);
                return;
            }
        }
        throw std::runtime_error("cannot create slash-commands scratch directory");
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
    std::int64_t next_pid_ = 9800;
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

    void render_once() {
        require(window_.render_surface_rgba("game/sprint/dashboard.star", "build_sprint_dashboard",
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

    void type_and_submit(const window::TabState& t, std::string_view text_to_send) {
        select(t);
        ci::Input text;
        text.kind = ci::InputKind::text;
        text.text = std::string(text_to_send);
        window_.route_input(text);
        require(window_.shell().draft_for_session(t.session_id).text == text_to_send,
                "typed text reached selected session draft");
        ci::Input enter;
        enter.kind = ci::InputKind::key_down;
        enter.key_sym = 13;
        window_.route_input(enter);
        require(pump_until([&] { return window_.shell().draft_for_session(t.session_id).text.empty(); }),
                "accepted input cleared selected session draft");
    }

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

void test_desktop_slash_command_suite(const char* repo_root) {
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

    unsigned sends = 0;
    PerSessionMockHost host([&](const std::string& seat, std::string_view line) -> std::vector<std::string> {
        if (seat != "alpha") return {};
        if (line.find(kTurn1Prompt) != std::string_view::npos) {
            ++sends;
            return {
                R"({"type":"stream_event","parent_tool_use_id":null,"event":{"type":"message_start","message":{"id":"sc-t1"}}})",
                std::string(R"({"type":"stream_event","parent_tool_use_id":null,"event":{"type":"content_block_delta","index":0,"delta":{"type":"text_delta","text":")") + kTurn1Partial + R"("}}})",
            };
        }
        if (line.find(kTurn2PathPrompt) != std::string_view::npos) {
            ++sends;
            return {
                R"({"type":"stream_event","parent_tool_use_id":null,"event":{"type":"message_start","message":{"id":"sc-t2"}}})",
                std::string(R"({"type":"stream_event","parent_tool_use_id":null,"event":{"type":"content_block_delta","index":0,"delta":{"type":"text_delta","text":")") + kTurn2Partial + R"("}}})",
            };
        }
        return {};
    });

    bus::ManualClock clock;
    engine::EngineConfig config;
    config.state_dir = state.path.string();
    config.game_dir = repo_root;
    config.day1_bridge_nova_clis = false;
    config.server_guid = "0193a6f2-4c1e-7d3b-9a52-61f0c8e2b802";
    config.clock_override = &clock;
    config.driver_process_host_override = &host;
    config.local_roster_window = true;

    std::uint64_t alpha_id = 0;
    std::size_t expected_entries_on_reopen = 0;
    {
        engine::UnifiedServerEngine server(config);
        const auto opening = server.open();
        if (!opening.ok()) throw std::runtime_error("fresh server: " + opening.what);
        Desktop desktop(server, config);

        const auto alpha = desktop.tab("alpha");
        alpha_id = alpha.session_id;
        const std::string alpha_sid = std::to_string(alpha_id);
        require(alpha_id != 0, "alpha has a valid primary session");

        // 1. Complete Turn 1 baseline.
        desktop.type_and_submit(alpha, kTurn1Prompt);
        require(desktop.pump_until([&] {
                    const auto* view = desktop.transcript(alpha_id);
                    return sends == 1 && view && is_visible_stream_prefix(view->streaming_text(), kTurn1Partial);
                }),
                "turn 1 displayed visible streaming prefix");

        host.enqueue_stdout("alpha", std::string(R"({"type":"stream_event","parent_tool_use_id":null,"event":{"type":"content_block_delta","index":0,"delta":{"type":"text_delta","text":")") + kTurn1Suffix + R"("}}})");
        host.enqueue_stdout("alpha", R"({"type":"stream_event","parent_tool_use_id":null,"event":{"type":"content_block_stop","index":0}})");
        host.enqueue_stdout("alpha", R"({"type":"stream_event","parent_tool_use_id":null,"event":{"type":"message_stop"}})");
        host.enqueue_stdout("alpha", std::string(R"({"type":"result","subtype":"success","is_error":false,"result":")") + kTurn1Answer + R"("})");
        require(desktop.pump_until([&] {
                    const auto* view = desktop.transcript(alpha_id);
                    return view && view->streaming_text().empty() && view->committed_entries().size() == 2 &&
                           view->committed_entries()[0].text == kTurn1Prompt &&
                           view->committed_entries()[1].text == kTurn1Answer;
                }),
                "turn 1 completed cleanly before slash command suite");

        auto submit_expecting_notice = [&](std::string_view cmd, std::string_view expected_substr,
                                           const char* label) {
            const auto* before = desktop.transcript(alpha_id);
            const std::size_t prev_count = before ? before->committed_entries().size() : 0;
            desktop.type_and_submit(alpha, cmd);
            require(desktop.pump_until([&] {
                        const auto* view = desktop.transcript(alpha_id);
                        return view && view->committed_entries().size() == prev_count + 1 &&
                               view->committed_entries().back().kind == window::TranscriptEntryKind::Notice &&
                               view->committed_entries().back().text.find(expected_substr) != std::string::npos;
                    }),
                    label);
        };

        // 2. Valid slash commands: /info, /usage, /model (query & set), /effort (query), /stop (idle).
        submit_expecting_notice("/info", "alpha", "/info appended session info notice");
        submit_expecting_notice("/usage", "", "/usage appended usage notice");
        submit_expecting_notice("/model", "Model: default", "/model query reported default");
        submit_expecting_notice("/model sonnet high", "Model set to `sonnet` with `high` effort",
                                "/model sonnet high updated model and effort");
        submit_expecting_notice("/effort", "Effort: high", "/effort query reported high");
        desktop.type_and_submit(alpha, "/stop");
        desktop.pump();
        require(sends == 1, "valid slash commands did not send prompts to driver");

        // 3. Malformed / unavailable / hint slash commands never crash or wedge the session.
        submit_expecting_notice("/model a b c", "Use /model [model [effort]]",
                                "malformed /model with extra args produced usage notice");
        submit_expecting_notice("/info extra", "Use /info",
                                "malformed /info with extra arg produced usage notice");
        submit_expecting_notice("/select example", "Use /account",
                                "/select produced account hint notice");
        submit_expecting_notice("/help", "/help is unavailable in this client",
                                "/help produced unavailable notice");

        const auto* after_slash = server.drivers().session(alpha_sid);
        require(after_slash && after_slash->open_turn == 0 &&
                    after_slash->config.model == "sonnet" && after_slash->config.effort == "high",
                "malformed slash commands left valid model/effort intact and session idle");
        require(sends == 1, "malformed/unavailable slash commands did not send prompts to driver");

        // 4. Path-like non-slash prompt (/tmp/example ...) routes as a normal Turn 2 prompt.
        const std::size_t before_t2 = desktop.transcript(alpha_id)->committed_entries().size();
        desktop.type_and_submit(alpha, kTurn2PathPrompt);
        require(desktop.pump_until([&] {
                    const auto* view = desktop.transcript(alpha_id);
                    return sends == 2 && view && is_visible_stream_prefix(view->streaming_text(), kTurn2Partial);
                }),
                "turn 2 path-like prompt dispatched and streamed cleanly after slash suite");

        host.enqueue_stdout("alpha", std::string(R"({"type":"stream_event","parent_tool_use_id":null,"event":{"type":"content_block_delta","index":0,"delta":{"type":"text_delta","text":")") + kTurn2Suffix + R"("}}})");
        host.enqueue_stdout("alpha", R"({"type":"stream_event","parent_tool_use_id":null,"event":{"type":"content_block_stop","index":0}})");
        host.enqueue_stdout("alpha", R"({"type":"stream_event","parent_tool_use_id":null,"event":{"type":"message_stop"}})");
        host.enqueue_stdout("alpha", std::string(R"({"type":"result","subtype":"success","is_error":false,"result":")") + kTurn2Answer + R"("})");
        require(desktop.pump_until([&] {
                    const auto* view = desktop.transcript(alpha_id);
                    const auto* drv = server.drivers().session(alpha_sid);
                    return drv && drv->open_turn == 0 && drv->next_turn == 3 &&
                           view && view->streaming_text().empty() &&
                           view->committed_entries().size() == before_t2 + 2 &&
                           view->committed_entries()[before_t2].text == kTurn2PathPrompt &&
                           view->committed_entries()[before_t2 + 1].text == kTurn2Answer;
                }),
                "turn 2 completed cleanly after slash command suite");
        expected_entries_on_reopen = desktop.transcript(alpha_id)->committed_entries().size();
        require(sends == 2 && host.spawned_specs().size() == 1,
                "exact send count (2) on single live driver");
    }

    // 5. Reopen server + desktop window: config + both turns + all notices survive with zero replay.
    {
        engine::UnifiedServerEngine server(config);
        const auto opening = server.open();
        if (!opening.ok()) throw std::runtime_error("reopened server: " + opening.what);
        Desktop desktop(server, config);

        const auto alpha = desktop.tab("alpha");
        require(alpha.session_id == alpha_id, "reopened roster retained alpha session identity");
        desktop.select(alpha);

        const auto* view = desktop.transcript(alpha_id);
        require(view && view->streaming_text().empty() &&
                    view->committed_entries().size() == expected_entries_on_reopen &&
                    view->committed_entries()[0].text == kTurn1Prompt &&
                    view->committed_entries()[1].text == kTurn1Answer &&
                    view->committed_entries()[expected_entries_on_reopen - 2].text == kTurn2PathPrompt &&
                    view->committed_entries().back().text == kTurn2Answer,
                "reopened window transcript preserved both turns and all slash notices in exact order");
        const auto* durable = server.drivers().session(std::to_string(alpha_id));
        require(durable && durable->open_turn == 0 && durable->next_turn == 3 &&
                    durable->config.model == "sonnet" && durable->config.effort == "high" &&
                    durable->transcript.size() == expected_entries_on_reopen,
                "reopened driver store preserved updated model/effort and full transcript");
        require(sends == 2 && host.spawned_specs().size() == 1,
                "reopen did not replay any prompts or slash commands");
    }
}

}  // namespace

int main(int argc, char** argv) {
    try {
        require(argc == 2, "expected the Nexus source root");
        test_desktop_slash_command_suite(argv[1]);
        std::cout << "desktop slash command suite: 5/5 phases passed\n";
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
}

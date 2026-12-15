#include "app/engine/engine.h"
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

constexpr char kTurn1Prompt[] = "Turn 1 with child agents active.";
constexpr char kTurn1Partial[] = "Turn 1 streaming ";
constexpr char kTurn1Suffix[] = "settled.";
constexpr char kTurn1Answer[] = "Turn 1 streaming settled.";

constexpr char kTurn2Prompt[] = "Turn 2 after child agents cleared.";
constexpr char kTurn2Partial[] = "Turn 2 streaming ";
constexpr char kTurn2Suffix[] = "settled.";
constexpr char kTurn2Answer[] = "Turn 2 streaming settled.";

void require(bool ok, const char* message) {
    if (!ok) throw std::runtime_error(message);
}

class Scratch {
public:
    Scratch() {
#ifndef _WIN32
        std::string tmpl = (fs::temp_directory_path() / "nexus-chagents-XXXXXX").string();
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
            auto candidate = base / ("nexus-chagents-" + std::to_string(attempt));
            if (fs::create_directory(candidate)) {
                path = std::move(candidate);
                return;
            }
        }
        throw std::runtime_error("cannot create child-agents scratch directory");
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
    std::int64_t next_pid_ = 10100;
    std::vector<drivers::HarnessLaunchSpec> spawned_;
    std::map<std::string, Handle*> handles_;
};

void put_session_agents(store::Store& store, const sync::SessionAgentsRecord& rec) {
    auto tx = store.begin();
    const auto encoded = sync::encode_session_agents_record(rec);
    require(tx->put(sync::kKindSessionAgents, std::to_string(rec.session_id), encoded).is_ok(),
            "put session_agents record");
    require(tx->commit().is_ok(), "commit session_agents record");
}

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
        window_.route_input(enter);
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

void require_clean_render(Desktop& desktop, std::uint64_t& anim_step, const char* label) {
    const auto frame = desktop.shell().render_active_frame(anim_step++);
    require(!frame.arena_overflow && frame.cmd_count > 0 && frame.node_count > 0, label);
}

void test_child_agents_lifecycle_reconnect_and_reopen(const char* repo_root) {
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

    unsigned alpha_sends = 0;
    PerSessionMockHost host([&](const std::string& seat, std::string_view line) -> std::vector<std::string> {
        if (seat != "alpha") return {};
        if (line.find(kTurn1Prompt) != std::string_view::npos) {
            ++alpha_sends;
            return {
                R"({"type":"stream_event","parent_tool_use_id":null,"event":{"type":"message_start","message":{"id":"ca-t1"}}})",
                std::string(R"({"type":"stream_event","parent_tool_use_id":null,"event":{"type":"content_block_delta","index":0,"delta":{"type":"text_delta","text":")") + kTurn1Partial + R"("}}})",
            };
        }
        if (line.find(kTurn2Prompt) != std::string_view::npos) {
            ++alpha_sends;
            return {
                R"({"type":"stream_event","parent_tool_use_id":null,"event":{"type":"message_start","message":{"id":"ca-t2"}}})",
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
    config.server_guid = "0193a6f2-4c1e-7d3b-9a52-61f0c8e2b804";
    config.clock_override = &clock;
    config.driver_process_host_override = &host;
    config.local_roster_window = true;

    std::uint64_t alpha_id = 0;
    std::uint64_t beta_id = 0;
    std::uint64_t anim_step = 1;

    auto make_agents_rec = [&](std::uint64_t sid, std::vector<sync::ChildAgentRun> children) {
        sync::SessionAgentsRecord rec;
        rec.session_id = sid;
        rec.harness = "claude";
        rec.parent_model = "sonnet";
        rec.parent_effort = "high";
        rec.child_count = static_cast<std::uint32_t>(children.size());
        rec.total_agents = 1u + rec.child_count;
        rec.children = std::move(children);
        return rec;
    };

    {
        engine::UnifiedServerEngine server(config);
        const auto opening = server.open();
        if (!opening.ok()) throw std::runtime_error("fresh server: " + opening.what);

        // 1 & 2. Boot desktop, drive 0 -> 3 -> 1 -> 0 child agents on alpha alongside Turn 1, zero bleed onto beta.
        {
            Desktop desktop(server, config);
            const auto alpha = desktop.tab("alpha");
            const auto beta = desktop.tab("beta");
            alpha_id = alpha.session_id;
            beta_id = beta.session_id;
            require(alpha_id != 0 && beta_id != 0 && alpha_id != beta_id,
                    "alpha and beta have distinct primary sessions");

            desktop.select(alpha);
            require(desktop.shell().agents_for_session(alpha_id) == nullptr &&
                        desktop.shell().agents_for_session(beta_id) == nullptr,
                    "both sessions start with zero replicated child agents");
            require_clean_render(desktop, anim_step, "initial 0-agent render succeeded");

            // Start Turn 1 on alpha.
            desktop.type_and_submit(alpha, kTurn1Prompt);
            const auto* stream1 = test::wait_for_stream(desktop, alpha_id);
            require(alpha_sends == 1 && stream1 &&
                        test::is_visible_stream_prefix(stream1->streaming_text(), kTurn1Partial),
                    "turn 1 displayed visible streaming prefix on alpha");

            // Transition alpha: 0 -> 3 running child agents.
            put_session_agents(server.store(), make_agents_rec(alpha_id, {
                {"worker-1", "sonnet", "high"},
                {"worker-2", "haiku", "low"},
                {"worker-3", "opus", "max"},
            }));
            require(desktop.pump_until([&] {
                        const auto* ag = desktop.shell().agents_for_session(alpha_id);
                        return ag && ag->child_count == 3 && ag->total_agents == 4 && ag->children.size() == 3;
                    }),
                    "WindowShell replicated 3 running child agents on alpha");
            require(desktop.shell().agents_for_session(beta_id) == nullptr,
                    "alpha child agents did not bleed onto beta");
            const auto* ag3 = desktop.shell().agents_for_session(alpha_id);
            require(ag3 && ag3->children[0].label == "worker-1" &&
                        ag3->children[1].label == "worker-2" &&
                        ag3->children[2].label == "worker-3",
                    "agents_for_session preserved exact 3 child agent labels");
            const std::string fmt3 = desktop.shell().format_agents_for_session(alpha_id);
            require(fmt3.find("sonnet") != std::string::npos &&
                        fmt3.find("haiku") != std::string::npos &&
                        fmt3.find("opus") != std::string::npos,
                    "format_agents_for_session listed all 3 child agent models");
            require_clean_render(desktop, anim_step, "3-child-agent render succeeded");

            // Transition alpha: 3 -> 1 running child agent.
            put_session_agents(server.store(), make_agents_rec(alpha_id, {
                {"worker-3", "opus", "max"},
            }));
            require(desktop.pump_until([&] {
                        const auto* ag = desktop.shell().agents_for_session(alpha_id);
                        return ag && ag->child_count == 1 && ag->total_agents == 2 &&
                               ag->children.size() == 1 && ag->children[0].label == "worker-3";
                    }),
                    "WindowShell replicated 3 -> 1 child-agent transition on alpha");
            require(desktop.shell().agents_for_session(beta_id) == nullptr,
                    "beta stayed clean after 3 -> 1 transition");
            require_clean_render(desktop, anim_step, "1-child-agent render succeeded");

            // Complete Turn 1 while worker-3 is still running, then transition 1 -> 0 idle.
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
                    "turn 1 settled cleanly alongside active child agent");

            put_session_agents(server.store(), make_agents_rec(alpha_id, {}));
            require(desktop.pump_until([&] {
                        const auto* ag = desktop.shell().agents_for_session(alpha_id);
                        return ag && ag->child_count == 0 && ag->total_agents == 1 && ag->children.empty();
                    }),
                    "WindowShell replicated 1 -> 0 idle child-agent transition on alpha");
            require_clean_render(desktop, anim_step, "0-child-agent idle render succeeded");

            // Spawn 2 child agents before disconnecting window to test mid-session reconnect catch-up.
            put_session_agents(server.store(), make_agents_rec(alpha_id, {
                {"recon-a", "sonnet", "high"},
                {"recon-b", "haiku", "low"},
            }));
            require(desktop.pump_until([&] {
                        const auto* ag = desktop.shell().agents_for_session(alpha_id);
                        return ag && ag->child_count == 2;
                    }),
                    "2 child agents active before window disconnect");
        }
        // Window disconnected here; server stays live with 2 active child agents + Turn 1 transcript.
        server.pump_sync();

        // 3. Reconnect fresh desktop window: snapshot catches up exact session_agents + Turn 1 transcript.
        {
            Desktop desktop(server, config);
            const auto alpha = desktop.tab("alpha");
            require(alpha.session_id == alpha_id, "reconnected window sees same alpha session");
            desktop.select(alpha);

            require(desktop.pump_until([&] {
                        const auto* ag = desktop.shell().agents_for_session(alpha_id);
                        const auto* view = desktop.transcript(alpha_id);
                        return ag && ag->child_count == 2 && ag->children.size() == 2 &&
                               ag->children[0].label == "recon-a" && ag->children[1].label == "recon-b" &&
                               view && view->streaming_text().empty() && view->committed_entries().size() == 2 &&
                               view->committed_entries()[1].text == kTurn1Answer;
                    }),
                    "reconnected window caught up exact 2 child agents and Turn 1 transcript");
            require(desktop.shell().agents_for_session(beta_id) == nullptr,
                    "beta remained clean after reconnect snapshot");
            require_clean_render(desktop, anim_step, "post-reconnect 2-child-agent render succeeded");

            // Clear child agents -> complete Turn 2 on alpha.
            put_session_agents(server.store(), make_agents_rec(alpha_id, {}));
            require(desktop.pump_until([&] {
                        const auto* ag = desktop.shell().agents_for_session(alpha_id);
                        return ag && ag->child_count == 0 && ag->children.empty();
                    }),
                    "cleared child agents before Turn 2");

            desktop.type_and_submit(alpha, kTurn2Prompt);
            const auto* stream2 = test::wait_for_stream(desktop, alpha_id);
            require(alpha_sends == 2 && stream2 &&
                        test::is_visible_stream_prefix(stream2->streaming_text(), kTurn2Partial),
                    "turn 2 displayed visible streaming prefix on alpha");

            host.enqueue_stdout("alpha", std::string(R"({"type":"stream_event","parent_tool_use_id":null,"event":{"type":"content_block_delta","index":0,"delta":{"type":"text_delta","text":")") + kTurn2Suffix + R"("}}})");
            host.enqueue_stdout("alpha", R"({"type":"stream_event","parent_tool_use_id":null,"event":{"type":"content_block_stop","index":0}})");
            host.enqueue_stdout("alpha", R"({"type":"stream_event","parent_tool_use_id":null,"event":{"type":"message_stop"}})");
            host.enqueue_stdout("alpha", std::string(R"({"type":"result","subtype":"success","is_error":false,"result":")") + kTurn2Answer + R"("})");
            require(desktop.pump_until([&] {
                        const auto* view = desktop.transcript(alpha_id);
                        return view && view->streaming_text().empty() && view->committed_entries().size() == 4 &&
                               view->committed_entries()[2].text == kTurn2Prompt &&
                               view->committed_entries()[3].text == kTurn2Answer;
                    }),
                    "turn 2 completed cleanly after clearing child agents");
            require_clean_render(desktop, anim_step, "post-turn-2 render succeeded");
        }
    }

    // 4. Full server + desktop reopen: both turns persist cleanly with zero replay.
    {
        engine::UnifiedServerEngine server(config);
        const auto opening = server.open();
        if (!opening.ok()) throw std::runtime_error("reopened server: " + opening.what);
        Desktop desktop(server, config);

        const auto alpha = desktop.tab("alpha");
        require(alpha.session_id == alpha_id, "reopened roster retained alpha session identity");
        desktop.select(alpha);

        const auto* view = desktop.transcript(alpha_id);
        require(view && view->streaming_text().empty() && view->committed_entries().size() == 4 &&
                    view->committed_entries()[0].text == kTurn1Prompt &&
                    view->committed_entries()[1].text == kTurn1Answer &&
                    view->committed_entries()[2].text == kTurn2Prompt &&
                    view->committed_entries()[3].text == kTurn2Answer,
                "reopened desktop window preserved both Turn 1 and Turn 2 verbatim");
        const auto* durable = server.drivers().session(std::to_string(alpha_id));
        require(durable && durable->open_turn == 0 && durable->next_turn == 3 &&
                    durable->transcript.size() == 4,
                "reopened driver store preserved both completed turns");
        require(alpha_sends == 2 && host.spawned_specs().size() == 1,
                "reopen did not replay Turn 1 or Turn 2");
    }
}

}  // namespace

int main(int argc, char** argv) {
    try {
        require(argc == 2, "expected the Nexus source root");
        test_child_agents_lifecycle_reconnect_and_reopen(argv[1]);
        std::cout << "desktop child-agents lifecycle, reconnect and reopen: 4/4 phases passed\n";
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
}

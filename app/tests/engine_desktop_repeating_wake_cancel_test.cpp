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

constexpr char kWake1Body[] = "ci-watch-v1-60s-payload";
constexpr char kWake1Partial[] = "Wake 1 partial ";
constexpr char kWake1Suffix[] = "settled.";
constexpr char kWake1Answer[] = "Wake 1 partial settled.";

constexpr char kWake2Body[] = "ci-watch-v2-120s-payload";
constexpr char kWake2Partial[] = "Wake 2 partial ";
constexpr char kWake2Suffix[] = "settled.";
constexpr char kWake2Answer[] = "Wake 2 partial settled.";

void require(bool ok, const char* message) {
    if (!ok) throw std::runtime_error(message);
}

bool is_visible_stream_prefix(std::string_view visible, std::string_view expected_prefix) {
    return !visible.empty() && expected_prefix.rfind(visible, 0) == 0;
}

class Scratch {
public:
    Scratch() {
#ifndef _WIN32
        std::string tmpl = (fs::temp_directory_path() / "nexus-repwake-XXXXXX").string();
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
            auto candidate = base / ("nexus-repwake-" + std::to_string(attempt));
            if (fs::create_directory(candidate)) {
                path = std::move(candidate);
                return;
            }
        }
        throw std::runtime_error("cannot create repeating-wake scratch directory");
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
    std::int64_t next_pid_ = 9900;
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

void test_repeating_wake_replace_cancel_and_reopen(const char* repo_root) {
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

    unsigned beta_sends = 0;
    PerSessionMockHost host([&](const std::string& seat, std::string_view line) -> std::vector<std::string> {
        if (seat != "beta") return {};
        if (line.find(kWake1Body) != std::string_view::npos) {
            ++beta_sends;
            return {
                R"({"type":"stream_event","parent_tool_use_id":null,"event":{"type":"message_start","message":{"id":"rw-1"}}})",
                std::string(R"({"type":"stream_event","parent_tool_use_id":null,"event":{"type":"content_block_delta","index":0,"delta":{"type":"text_delta","text":")") + kWake1Partial + R"("}}})",
            };
        }
        if (line.find(kWake2Body) != std::string_view::npos) {
            ++beta_sends;
            return {
                R"({"type":"stream_event","parent_tool_use_id":null,"event":{"type":"message_start","message":{"id":"rw-2"}}})",
                std::string(R"({"type":"stream_event","parent_tool_use_id":null,"event":{"type":"content_block_delta","index":0,"delta":{"type":"text_delta","text":")") + kWake2Partial + R"("}}})",
            };
        }
        return {};
    });

    bus::ManualClock clock(1'796'000'000'000ULL);
    engine::EngineConfig config;
    config.state_dir = state.path.string();
    config.game_dir = repo_root;
    config.day1_bridge_nova_clis = false;
    config.server_guid = "0193a6f2-4c1e-7d3b-9a52-61f0c8e2b803";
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
        const std::string beta_sid = std::to_string(beta_id);
        require(alpha_id != 0 && beta_id != 0 && alpha_id != beta_id,
                "alpha and beta have distinct primary sessions");

        // Keep user focused on alpha while beta's driver runs in the background.
        desktop.select(alpha);
        require(server.drivers().start_driver(beta_sid).is_ok(), "start beta mock driver");
        desktop.pump();
        require(desktop.shell().focused_composer_session() == alpha_id,
                "alpha composer owns focus before wakes");

        // 1. Schedule repeating wake (every = "60s", key = "ci-watch") targeting beta.
        bus::ScheduleRequest req1;
        req1.author_ai = "alpha";
        req1.to = "beta";
        req1.subject = "ci-watch-v1";
        req1.body = kWake1Body;
        req1.every = "5m";
        req1.key = "ci-watch";
        const auto r1 = server.bus().schedule(req1);
        require(r1.status.ok && !r1.id.empty() && r1.every_ms == 300'000ULL,
                "scheduled initial 60s repeating wake ci-watch");

        // Before due time: zero firings.
        desktop.pump();
        require(beta_sends == 0, "wake did not fire before 60s");

        // 2. Advance clock +65s -> fires once in background without stealing focus from alpha.
        clock.advance(305'000ULL);
        require(desktop.pump_until([&] {
                    const auto* view = desktop.transcript(beta_id);
                    return beta_sends == 1 && view && is_visible_stream_prefix(view->streaming_text(), kWake1Partial);
                }),
                "first 60s wake fired once and streamed on beta");
        require(desktop.shell().focused_composer_session() == alpha_id,
                "background wake firing did not steal focus from alpha");

        host.enqueue_stdout("beta", std::string(R"({"type":"stream_event","parent_tool_use_id":null,"event":{"type":"content_block_delta","index":0,"delta":{"type":"text_delta","text":")") + kWake1Suffix + R"("}}})");
        host.enqueue_stdout("beta", R"({"type":"stream_event","parent_tool_use_id":null,"event":{"type":"content_block_stop","index":0}})");
        host.enqueue_stdout("beta", R"({"type":"stream_event","parent_tool_use_id":null,"event":{"type":"message_stop"}})");
        host.enqueue_stdout("beta", std::string(R"({"type":"result","subtype":"success","is_error":false,"result":")") + kWake1Answer + R"("})");
        require(desktop.pump_until([&] {
                    const auto* drv = server.drivers().session(beta_sid);
                    const auto* view = desktop.transcript(beta_id);
                    return drv && drv->open_turn == 0 && view && view->streaming_text().empty() &&
                           view->committed_entries().size() == 2 &&
                           view->committed_entries()[1].text == kWake1Answer;
                }),
                "first wake turn settled cleanly on beta");
        require(beta_sends == 1, "first wake fired exactly once");

        // 3. Replace repeating wake by same key = "ci-watch" with every = "120s".
        bus::ScheduleRequest req2;
        req2.author_ai = "alpha";
        req2.to = "beta";
        req2.subject = "ci-watch-v2";
        req2.body = kWake2Body;
        req2.every = "10m";
        req2.key = "ci-watch";
        const auto r2 = server.bus().schedule(req2);
        require(r2.status.ok && !r2.id.empty() && r2.replaced_id == r1.id && r2.every_ms == 600'000ULL,
                "replaced repeating wake ci-watch with 120s cadence");

        // Advance +60s (total +125s, past old 60s cadence) -> must NOT fire!
        clock.advance(305'000ULL);
        desktop.pump();
        require(beta_sends == 1, "old 60s cadence did not fire after replace-by-key");

        // Advance +65s (total +190s, past new 120s cadence) -> fires once with v2 body!
        clock.advance(305'000ULL);
        require(desktop.pump_until([&] {
                    const auto* view = desktop.transcript(beta_id);
                    return beta_sends == 2 && view && is_visible_stream_prefix(view->streaming_text(), kWake2Partial);
                }),
                "replaced 120s wake fired once and streamed on beta");
        require(desktop.shell().focused_composer_session() == alpha_id,
                "second background wake did not steal focus from alpha");

        host.enqueue_stdout("beta", std::string(R"({"type":"stream_event","parent_tool_use_id":null,"event":{"type":"content_block_delta","index":0,"delta":{"type":"text_delta","text":")") + kWake2Suffix + R"("}}})");
        host.enqueue_stdout("beta", R"({"type":"stream_event","parent_tool_use_id":null,"event":{"type":"content_block_stop","index":0}})");
        host.enqueue_stdout("beta", R"({"type":"stream_event","parent_tool_use_id":null,"event":{"type":"message_stop"}})");
        host.enqueue_stdout("beta", std::string(R"({"type":"result","subtype":"success","is_error":false,"result":")") + kWake2Answer + R"("})");
        require(desktop.pump_until([&] {
                    const auto* drv = server.drivers().session(beta_sid);
                    const auto* view = desktop.transcript(beta_id);
                    return drv && drv->open_turn == 0 && view && view->streaming_text().empty() &&
                           view->committed_entries().size() == 4 &&
                           view->committed_entries()[1].text == kWake1Answer &&
                           view->committed_entries()[3].text == kWake2Answer;
                }),
                "second wake turn settled cleanly on beta");

        // 4. Cancel ci-watch and advance +300s -> zero further firings.
        require(server.bus().cancel_wake("alpha", r2.id).ok, "cancel repeating wake ci-watch");
        clock.advance(1'200'000ULL);
        desktop.pump();
        require(beta_sends == 2, "cancelled wake did not fire after +300s");
    }

    // 5. Reopen server + desktop window, advance +300s: zero further firings, both wake replies persist.
    {
        engine::UnifiedServerEngine server(config);
        const auto opening = server.open();
        if (!opening.ok()) throw std::runtime_error("reopened server: " + opening.what);
        Desktop desktop(server, config);

        const auto beta = desktop.tab("beta");
        const std::string beta_sid = std::to_string(beta_id);
        require(beta.session_id == beta_id, "reopened roster retained beta session identity");
        require(server.drivers().start_driver(beta_sid).is_ok(), "restart beta driver after reopen");

        clock.advance(1'200'000ULL);
        desktop.pump();
        require(beta_sends == 2, "cancelled wake remained silent after reopen and +300s");

        desktop.select(beta);
        const auto* view = desktop.transcript(beta_id);
        require(view && view->streaming_text().empty() && view->committed_entries().size() == 4 &&
                    view->committed_entries()[0].text.find(kWake1Body) != std::string::npos &&
                    view->committed_entries()[1].text == kWake1Answer &&
                    view->committed_entries()[2].text.find(kWake2Body) != std::string::npos &&
                    view->committed_entries()[3].text == kWake2Answer,
                "reopened beta desktop transcript preserved both wake turns verbatim");
        const auto* durable = server.drivers().session(beta_sid);
        require(durable && durable->open_turn == 0 && durable->transcript.size() == 4,
                "reopened driver store preserved both wake turns");
    }
}

}  // namespace

int main(int argc, char** argv) {
    try {
        require(argc == 2, "expected the Nexus source root");
        test_repeating_wake_replace_cancel_and_reopen(argv[1]);
        std::cout << "desktop repeating wake replace/cancel/reopen: 5/5 phases passed\n";
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
}

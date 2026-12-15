#include "app/engine/engine.h"
#include "desktop_stream_wait.h"

#include <atomic>
#include <chrono>
#include <cstdint>
#include <deque>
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

constexpr char kAlphaPrompt1[] = "Alpha, stand by while timer ticks.";
constexpr char kAlphaPartial1[] = "Alpha standing ";
constexpr char kAlphaTail1[] = "by.";
constexpr char kAlphaAnswer1[] = "Alpha standing by.";

constexpr char kWakeSubject[] = "scheduled-check";
constexpr char kWakeBody[] = "scheduled-wake-payload-for-beta";
constexpr char kBetaWakePartial[] = "Beta woke ";
constexpr char kBetaWakeTail[] = "on schedule.";
constexpr char kBetaWakeAnswer[] = "Beta woke on schedule.";

void require(bool ok, const char* message) {
    if (!ok) throw std::runtime_error(message);
}

class Scratch {
public:
    Scratch() {
        const auto base = fs::temp_directory_path();
#if !defined(_WIN32)
        std::string tmpl = (base / "nexus-sched-wake-XXXXXX").string();
        std::vector<char> buf(tmpl.begin(), tmpl.end());
        buf.push_back('\0');
        char* created = ::mkdtemp(buf.data());
        require(created != nullptr, "cannot create scheduled-wake scratch directory");
        path = fs::path(created);
#else
        static std::atomic<std::uint64_t> counter{0};
        const auto pid = static_cast<unsigned long>(_getpid());
        const auto stamp = std::chrono::steady_clock::now().time_since_epoch().count();
        for (unsigned attempt = 0; attempt < 64; ++attempt) {
            const auto seq = counter.fetch_add(1, std::memory_order_relaxed);
            auto candidate = base / ("nexus-sched-wake-" + std::to_string(pid) + "-" +
                                     std::to_string(stamp) + "-" + std::to_string(seq));
            if (fs::create_directory(candidate)) {
                path = std::move(candidate);
                return;
            }
        }
        throw std::runtime_error("cannot create scheduled-wake scratch directory");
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

class PerSessionMockHost final : public drivers::ProcessHost {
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

    drivers::Status adopt(const drivers::HandoverProcessState&, std::unique_ptr<drivers::ProcessHandle>&) override {
        return drivers::Status::refused("adopt unused in fixture");
    }

    void enqueue_stdout(const std::string& seat, std::string line) {
        auto it = handles_.find(seat);
        require(it != handles_.end() && it->second != nullptr, "target mock driver is not alive");
        it->second->stdout_lines.push_back(std::move(line));
    }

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
            if (exited_) return drivers::Status::failed("mock process exited");
            if (host_.on_write_) {
                for (auto& reply : host_.on_write_(seat_, line)) {
                    stdout_lines.push_back(std::move(reply));
                }
            }
            return drivers::Status::ok();
        }

        drivers::Status close_stdin() override { return drivers::Status::ok(); }

        drivers::Status read_lines(int, std::vector<std::string>& lines_out, bool& eof_out) override {
            lines_out.clear();
            while (!stdout_lines.empty()) {
                lines_out.push_back(std::move(stdout_lines.front()));
                stdout_lines.pop_front();
            }
            eof_out = exited_ && stdout_lines.empty();
            return drivers::Status::ok();
        }

        drivers::ProcessExit poll_exit() override {
            return drivers::ProcessExit{exited_, exit_status_, exit_signal_};
        }

        drivers::Status terminate(bool force) override {
            if (!exited_) {
                exited_ = true;
                exit_signal_ = force ? 9 : 15;
            }
            return drivers::Status::ok();
        }

        std::int64_t pid() const override { return pid_; }

        drivers::Status detach_for_handover(drivers::HandoverProcessState&) override {
            return drivers::Status::refused("handover unused in fixture");
        }

        std::deque<std::string> stdout_lines;

    private:
        PerSessionMockHost& host_;
        std::string seat_;
        std::int64_t pid_;
        bool exited_ = false;
        std::optional<int> exit_status_;
        std::optional<int> exit_signal_;
    };

    ReplyFn on_write_;
    std::int64_t next_pid_ = 4001;
    std::vector<drivers::HarnessLaunchSpec> spawned_;
    std::map<std::string, Handle*> handles_;
};

std::string make_text_delta(std::string_view delta) {
    return std::string(R"({"type":"stream_event","parent_tool_use_id":null,"event":{"type":"content_block_delta","index":0,"delta":{"type":"text_delta","text":")") +
           std::string(delta) + R"("}}})";
}

void enqueue_completion(PerSessionMockHost& host,
                        const std::string& seat,
                        std::string_view tail_delta,
                        std::string_view full_answer) {
    host.enqueue_stdout(seat, make_text_delta(tail_delta));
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
        require(window_.window_sync() && window_.window_sync()->ready(), "desktop WindowSync became ready");
    }
    ~Desktop() { server_.stop_sync_channel(); }

    void pump() {
        for (unsigned round = 0; round < 8; ++round) {
            server_.pump_sync();
            require(window_.render_surface_rgba("game/sprint/dashboard.star", "build_sprint_dashboard",
                                                "", ++frame_, 640, 360, rgba_, 1.0f, nullptr, true)
                        .ok(),
                    "render desktop frame");
        }
    }

    template <class Pred>
    bool pump_until(Pred&& pred, unsigned max_rounds = 16) {
        for (unsigned i = 0; i < max_rounds; ++i) {
            if (pred()) return true;
            pump();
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
        require(shell.focused_composer_session() == t.session_id, "selected tab composer owns focus");
    }

    void type_and_submit(const window::TabState& t, std::string_view prompt) {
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
        window_.route_input(enter);
        pump();
        require(shell.draft_for_session(t.session_id).text.empty(), "accepted command cleared draft");
    }

    std::uint64_t selected_session() const {
        return window_.shell().focused_composer_session();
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

void require_alpha_settled(const Desktop& desktop, std::uint64_t alpha_id, const char* context) {
    const auto* view = desktop.transcript(alpha_id);
    require(view != nullptr && view->streaming_text().empty(), context);
    const auto& entries = view->committed_entries();
    require(entries.size() == 2 &&
                entries[0].kind == window::TranscriptEntryKind::Person &&
                entries[0].text == kAlphaPrompt1 &&
                entries[1].kind == window::TranscriptEntryKind::Ai &&
                entries[1].closed && entries[1].text == kAlphaAnswer1,
            context);
}

void require_beta_woke_settled(const Desktop& desktop, std::uint64_t beta_id, const char* context) {
    const auto* view = desktop.transcript(beta_id);
    require(view != nullptr && view->streaming_text().empty(), context);
    const auto& entries = view->committed_entries();
    require(entries.size() == 2 &&
                entries[0].text.find(kWakeBody) != std::string::npos &&
                entries[1].kind == window::TranscriptEntryKind::Ai &&
                entries[1].closed && entries[1].text == kBetaWakeAnswer,
            context);
}

void test_desktop_scheduled_wake(const char* repo_root) {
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
    unsigned beta_sends = 0;
    PerSessionMockHost host([&](const std::string& seat, std::string_view line) -> std::vector<std::string> {
        if (seat == "alpha" && line.find(kAlphaPrompt1) != std::string_view::npos) {
            ++alpha_sends;
            return {
                R"({"type":"stream_event","parent_tool_use_id":null,"event":{"type":"message_start","message":{"id":"alpha-msg-1"}}})",
                make_text_delta(kAlphaPartial1),
            };
        }
        if (seat == "beta" && line.find(kWakeBody) != std::string_view::npos) {
            ++beta_sends;
            return {
                R"({"type":"stream_event","parent_tool_use_id":null,"event":{"type":"message_start","message":{"id":"beta-wake-1"}}})",
                make_text_delta(kBetaWakePartial),
            };
        }
        return {};
    });

    bus::ManualClock clock;
    clock.advance(1'700'000'000'000ULL);

    engine::EngineConfig config;
    config.state_dir = state.path.string();
    config.roster_selection_path = (state.path / "desktop-selection.bin").string();
    config.game_dir = repo_root;
    config.day1_bridge_nova_clis = false;
    config.server_guid = "0193a6f2-4c1e-7d3b-9a52-61f0c8e2b7cc";
    config.clock_override = &clock;
    config.driver_process_host_override = &host;
    config.local_roster_window = true;

    std::uint64_t alpha_id = 0;
    std::uint64_t beta_id = 0;

    {
        engine::UnifiedServerEngine server(config);
        const auto opening = server.open();
        if (!opening.ok()) throw std::runtime_error("open server: " + opening.what);
        Desktop desktop(server, config);

        const auto alpha = desktop.tab("alpha");
        const auto beta = desktop.tab("beta");
        alpha_id = alpha.session_id;
        beta_id = beta.session_id;
        require(alpha_id != 0 && beta_id != 0 && alpha_id != beta_id,
                "alpha and beta have distinct primary sessions");

        // 1. User selects alpha and completes human turn 1.
        desktop.type_and_submit(alpha, kAlphaPrompt1);
        require(alpha_sends == 1 && host.spawned_specs().size() == 1,
                "alpha human turn 1 launched alpha once");
        const auto* alpha_stream = nexus::app::test::wait_for_stream(desktop, alpha_id);
        require(alpha_stream && nexus::app::test::is_visible_stream_prefix(alpha_stream->streaming_text(), kAlphaPartial1),
                "alpha streamed partial turn 1 answer");
        enqueue_completion(host, "alpha", kAlphaTail1, kAlphaAnswer1);
        desktop.pump();
        require_alpha_settled(desktop, alpha_id, "alpha settled human turn 1 cleanly");

        // 2. Schedule a future bus wake targeting beta (+60s) and tick before deadline.
        require(server.drivers().start_driver(std::to_string(beta_id)).is_ok(),
                "start beta driver for scheduled wake delivery");
        desktop.pump();
        require(desktop.selected_session() == alpha_id, "user remains focused on alpha tab");

        bus::ScheduleRequest req;
        req.from_session = alpha_id;
        req.author_ai = "alpha";
        req.to = "beta";
        req.subject = kWakeSubject;
        req.body = kWakeBody;
        req.in = "60s";
        const auto sched = server.bus().schedule(req);
        require(sched.status.ok, "server.bus().schedule(+60s -> beta) succeeded");

        // Tick at +30s (before due time) -> zero sends to beta.
        clock.advance(30'000ULL);
        (void)server.tick_bus();
        desktop.pump();
        require(beta_sends == 0, "scheduled wake did not fire before +60s deadline");
        const auto* beta_before = desktop.transcript(beta_id);
        require(!beta_before || (beta_before->committed_entries().empty() && beta_before->streaming_text().empty()),
                "beta transcript stayed empty before wake deadline");

        // 3. Advance past deadline (+35s -> +65s total) + tick bus -> wake fires exactly once in background.
        clock.advance(35'000ULL);
        (void)server.tick_bus();
        require(desktop.pump_until([&] { return beta_sends == 1; }),
                "scheduled wake fired to beta once clock passed deadline");
        const auto* beta_stream = nexus::app::test::wait_for_stream(desktop, beta_id);
        require(beta_stream && nexus::app::test::is_visible_stream_prefix(beta_stream->streaming_text(), kBetaWakePartial),
                "beta streamed scheduled wake reply in background");
        require(desktop.selected_session() == alpha_id,
                "scheduled wake to beta did not steal focus from alpha");
        require_alpha_settled(desktop, alpha_id,
                              "scheduled wake to beta did not disturb alpha transcript");

        enqueue_completion(host, "beta", kBetaWakeTail, kBetaWakeAnswer);
        require(desktop.pump_until([&] {
                    const auto* v = desktop.transcript(beta_id);
                    return v && v->streaming_text().empty() && v->committed_entries().size() == 2;
                }),
                "beta settled scheduled wake reply in background");
        require_beta_woke_settled(desktop, beta_id, "beta settled scheduled wake reply cleanly");
        require(desktop.selected_session() == alpha_id,
                "beta wake completion kept focus on alpha");

        // 4. Switch to beta tab, verify wake prompt + reply, advance clock further -> zero duplicate firing.
        desktop.select(beta);
        require(desktop.selected_session() == beta_id, "switching to beta focused beta composer");
        require_beta_woke_settled(desktop, beta_id, "beta tab displays wake prompt and reply cleanly");

        clock.advance(120'000ULL);
        (void)server.tick_bus();
        desktop.pump();
        require(beta_sends == 1, "advancing clock further did not re-fire one-shot wake");
    }

    // Reopen server + desktop after further clock advance -> verbatim persistence, zero duplicate wake firing.
    clock.advance(120'000ULL);
    {
        engine::UnifiedServerEngine server(config);
        const auto opening = server.open();
        if (!opening.ok()) throw std::runtime_error("reopen server: " + opening.what);
        Desktop desktop(server, config);
        (void)server.tick_bus();
        desktop.pump();

        const auto alpha = desktop.tab("alpha");
        const auto beta = desktop.tab("beta");
        require(alpha.session_id == alpha_id && beta.session_id == beta_id,
                "reopened roster retained alpha and beta session identities");
        require_alpha_settled(desktop, alpha_id, "reopened alpha transcript persisted verbatim");
        require_beta_woke_settled(desktop, beta_id, "reopened beta transcript persisted verbatim");
        require(alpha_sends == 1 && beta_sends == 1 && host.spawned_specs().size() == 2,
                "reopen caused zero duplicate wake firing or driver relaunches");
    }
}

}  // namespace

int main(int argc, char** argv) {
    try {
        require(argc == 2, "expected the Nexus source root");
        test_desktop_scheduled_wake(argv[1]);
        std::cout << "desktop scheduled bus wake, background settlement, tab switch, and reopen passed\n";
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
}

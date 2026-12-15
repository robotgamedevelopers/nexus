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

constexpr char kAlphaPrompt1[] = "Alpha, post board updates.";
constexpr char kAlphaPartial1[] = "Alpha board ";
constexpr char kAlphaTail1[] = "posted.";
constexpr char kAlphaAnswer1[] = "Alpha board posted.";

constexpr char kBetaPrompt1[] = "Beta, confirm claimed board item.";
constexpr char kBetaPartial1[] = "Beta item ";
constexpr char kBetaTail1[] = "claimed.";
constexpr char kBetaAnswer1[] = "Beta item claimed.";

constexpr char kSharedNoteText[] = "shared-board-item: release checklist open";
constexpr char kDirectedNoteText[] = "directed-board-item: beta review PR";
constexpr char kPrivateNoteText[] = "private-alpha-scratch-note";

void require(bool ok, const char* message) {
    if (!ok) throw std::runtime_error(message);
}

class Scratch {
public:
    Scratch() {
        const auto base = fs::temp_directory_path();
#if !defined(_WIN32)
        std::string tmpl = (base / "nexus-board-rt-XXXXXX").string();
        std::vector<char> buf(tmpl.begin(), tmpl.end());
        buf.push_back('\0');
        char* created = ::mkdtemp(buf.data());
        require(created != nullptr, "cannot create board-roundtrip scratch directory");
        path = fs::path(created);
#else
        static std::atomic<std::uint64_t> counter{0};
        const auto pid = static_cast<unsigned long>(_getpid());
        const auto stamp = std::chrono::steady_clock::now().time_since_epoch().count();
        for (unsigned attempt = 0; attempt < 64; ++attempt) {
            const auto seq = counter.fetch_add(1, std::memory_order_relaxed);
            auto candidate = base / ("nexus-board-rt-" + std::to_string(pid) + "-" +
                                     std::to_string(stamp) + "-" + std::to_string(seq));
            if (fs::create_directory(candidate)) {
                path = std::move(candidate);
                return;
            }
        }
        throw std::runtime_error("cannot create board-roundtrip scratch directory");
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
    std::int64_t next_pid_ = 5001;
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

void require_two_entry_turn(const Desktop& desktop,
                            std::uint64_t session_id,
                            std::string_view prompt,
                            std::string_view answer,
                            const char* context) {
    const auto* view = desktop.transcript(session_id);
    require(view != nullptr && view->streaming_text().empty(), context);
    const auto& entries = view->committed_entries();
    require(entries.size() == 2 &&
                entries[0].kind == window::TranscriptEntryKind::Person &&
                entries[0].text == prompt &&
                entries[1].kind == window::TranscriptEntryKind::Ai &&
                entries[1].closed && entries[1].text == answer,
            context);
}

void test_desktop_board_roundtrip(const char* repo_root) {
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
                R"({"type":"stream_event","parent_tool_use_id":null,"event":{"type":"message_start","message":{"id":"alpha-board-1"}}})",
                make_text_delta(kAlphaPartial1),
            };
        }
        if (seat == "beta" && line.find(kBetaPrompt1) != std::string_view::npos) {
            ++beta_sends;
            return {
                R"({"type":"stream_event","parent_tool_use_id":null,"event":{"type":"message_start","message":{"id":"beta-board-1"}}})",
                make_text_delta(kBetaPartial1),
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
    config.server_guid = "0193a6f2-4c1e-7d3b-9a52-61f0c8e2b7dd";
    config.clock_override = &clock;
    config.driver_process_host_override = &host;
    config.local_roster_window = true;

    std::uint64_t alpha_id = 0;
    std::uint64_t beta_id = 0;
    std::string shared_id;
    std::string directed_id;
    std::string private_id;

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

        // 1. Complete human Turn 1 on alpha.
        desktop.type_and_submit(alpha, kAlphaPrompt1);
        require(alpha_sends == 1 && host.spawned_specs().size() == 1,
                "alpha turn 1 launched alpha once");
        const auto* alpha_stream = nexus::app::test::wait_for_stream(desktop, alpha_id);
        require(alpha_stream && nexus::app::test::is_visible_stream_prefix(alpha_stream->streaming_text(), kAlphaPartial1),
                "alpha streamed partial turn 1 answer");
        enqueue_completion(host, "alpha", kAlphaTail1, kAlphaAnswer1);
        desktop.pump();
        require_two_entry_turn(desktop, alpha_id, kAlphaPrompt1, kAlphaAnswer1,
                               "alpha settled human turn 1 cleanly");

        // 2. Post shared, directed (to beta), and private (to alpha) board notes.
        {
            bus::BoardPostRequest shared_req;
            shared_req.author_ai = "alpha";
            shared_req.text = kSharedNoteText;
            const auto rc = server.bus().board_post(shared_req);
            require(rc.status.ok && !rc.id.empty(), "post shared board note succeeded");
            shared_id = rc.id;
        }
        {
            bus::BoardPostRequest dir_req;
            dir_req.author_ai = "alpha";
            dir_req.to_ai = "beta";
            dir_req.text = kDirectedNoteText;
            const auto rc = server.bus().board_post(dir_req);
            require(rc.status.ok && !rc.id.empty(), "post directed board note succeeded");
            directed_id = rc.id;
        }
        {
            bus::BoardPostRequest priv_req;
            priv_req.author_ai = "alpha";
            priv_req.to_ai = "alpha";
            priv_req.text = kPrivateNoteText;
            const auto rc = server.bus().board_post(priv_req);
            require(rc.status.ok && !rc.id.empty(), "post private board note succeeded");
            private_id = rc.id;
        }

        // Verify visibility rules via board() and board_read().
        const std::string beta_board = server.bus().board("beta", false);
        require(beta_board.find(shared_id) != std::string::npos &&
                    beta_board.find(directed_id) != std::string::npos &&
                    beta_board.find(private_id) == std::string::npos,
                "beta board listing shows shared + directed and hides alpha private note");

        const std::string alpha_board = server.bus().board("alpha", false);
        require(alpha_board.find(shared_id) != std::string::npos &&
                    alpha_board.find(directed_id) != std::string::npos &&
                    alpha_board.find(private_id) != std::string::npos,
                "alpha board listing shows shared, posted-by-self directed, and own private note");

        bus::BoardNote note_out;
        std::string fmt;
        require(server.bus().board_read("beta", shared_id, note_out, fmt).ok &&
                    note_out.text == kSharedNoteText && note_out.taken_by.empty(),
                "beta reads shared note");
        require(server.bus().board_read("beta", directed_id, note_out, fmt).ok &&
                    note_out.text == kDirectedNoteText && note_out.taken_by.empty(),
                "beta reads directed note");
        require(!server.bus().board_read("beta", private_id, note_out, fmt).ok,
                "beta cannot read alpha private note");
        require(server.bus().board_read("alpha", private_id, note_out, fmt).ok &&
                    note_out.text == kPrivateNoteText,
                "alpha reads own private note");

        // Take directed note cleanly and verify double-take is cleanly rejected without corruption.
        const auto take1 = server.bus().board_take("beta", directed_id);
        require(take1.status.ok && take1.note.id == directed_id &&
                    take1.note.taken_by == "beta" && take1.note.text == kDirectedNoteText,
                "beta took directed note cleanly");

        const auto take2_beta = server.bus().board_take("beta", directed_id);
        require(!take2_beta.status.ok && take2_beta.already_taken_by == "beta",
                "double-take by beta cleanly rejected with already_taken_by=beta");

        const auto take2_alpha = server.bus().board_take("alpha", directed_id);
        require(!take2_alpha.status.ok && take2_alpha.already_taken_by == "beta",
                "double-take by alpha cleanly rejected with already_taken_by=beta");

        const std::string beta_open_after = server.bus().board("beta", false);
        require(beta_open_after.find(shared_id) != std::string::npos &&
                    beta_open_after.find(directed_id) == std::string::npos,
                "open board listing hides taken directed note while keeping shared note open");
        require(server.bus().board_read("beta", directed_id, note_out, fmt).ok &&
                    note_out.taken_by == "beta" && note_out.text == kDirectedNoteText,
                "board_read after double-take preserved taken_by=beta without corruption");

        // 3. Complete human Turn 1 on beta.
        desktop.type_and_submit(beta, kBetaPrompt1);
        require(beta_sends == 1 && host.spawned_specs().size() == 2,
                "beta turn 1 launched beta once");
        const auto* beta_stream = nexus::app::test::wait_for_stream(desktop, beta_id);
        require(beta_stream && nexus::app::test::is_visible_stream_prefix(beta_stream->streaming_text(), kBetaPartial1),
                "beta streamed partial turn 1 answer");
        enqueue_completion(host, "beta", kBetaTail1, kBetaAnswer1);
        desktop.pump();
        require_two_entry_turn(desktop, beta_id, kBetaPrompt1, kBetaAnswer1,
                               "beta settled human turn 1 cleanly");
        require_two_entry_turn(desktop, alpha_id, kAlphaPrompt1, kAlphaAnswer1,
                               "alpha transcript stayed intact after board ops and beta turn 1");
    }

    // 4. Full server + desktop reopen on same state_dir -> board state + transcripts persist verbatim, 0 replay.
    {
        engine::UnifiedServerEngine server(config);
        const auto opening = server.open();
        if (!opening.ok()) throw std::runtime_error("reopen server: " + opening.what);
        Desktop desktop(server, config);

        const auto alpha = desktop.tab("alpha");
        const auto beta = desktop.tab("beta");
        require(alpha.session_id == alpha_id && beta.session_id == beta_id,
                "reopened roster retained alpha and beta session identities");
        require_two_entry_turn(desktop, alpha_id, kAlphaPrompt1, kAlphaAnswer1,
                               "reopened alpha transcript persisted verbatim");
        require_two_entry_turn(desktop, beta_id, kBetaPrompt1, kBetaAnswer1,
                               "reopened beta transcript persisted verbatim");

        // Verify persisted board state (open vs taken vs private + double-take still refused).
        const std::string beta_open_reopened = server.bus().board("beta", false);
        require(beta_open_reopened.find(shared_id) != std::string::npos &&
                    beta_open_reopened.find(directed_id) == std::string::npos &&
                    beta_open_reopened.find(private_id) == std::string::npos,
                "reopened open board listing matches persisted open/taken/private state");

        bus::BoardNote note_out;
        std::string fmt;
        require(server.bus().board_read("beta", shared_id, note_out, fmt).ok &&
                    note_out.taken_by.empty() && note_out.text == kSharedNoteText,
                "reopened shared note stayed open verbatim");
        require(server.bus().board_read("beta", directed_id, note_out, fmt).ok &&
                    note_out.taken_by == "beta" && note_out.text == kDirectedNoteText,
                "reopened directed note stayed taken by beta verbatim");
        require(!server.bus().board_read("beta", private_id, note_out, fmt).ok,
                "reopened private note stayed hidden from beta");
        require(server.bus().board_read("alpha", private_id, note_out, fmt).ok &&
                    note_out.text == kPrivateNoteText,
                "reopened private note persisted verbatim for alpha");

        const auto reopen_double_take = server.bus().board_take("alpha", directed_id);
        require(!reopen_double_take.status.ok && reopen_double_take.already_taken_by == "beta",
                "reopened double-take on taken note still cleanly rejected");

        require(alpha_sends == 1 && beta_sends == 1 && host.spawned_specs().size() == 2,
                "reopen caused zero duplicate sends or driver relaunches");
    }
}

}  // namespace

int main(int argc, char** argv) {
    try {
        require(argc == 2, "expected the Nexus source root");
        test_desktop_board_roundtrip(argv[1]);
        std::cout << "desktop board post/read/take, concurrent composer turns, and reopen passed\n";
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
}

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

constexpr char kPrompt1[] = "Prompt 1: stream, queue two more, interleave notice.";
constexpr char kPart1[] = "part one";
constexpr char kNotice[] = "Mid-turn notice: peer ping.";
constexpr char kPart2[] = " part two";
constexpr char kTurn1Full[] = "part one part two";

constexpr char kPrompt2[] = "Prompt 2: second in FIFO queue.";
constexpr char kAnswer2[] = "Answer 2: second turn done.";

constexpr char kPrompt3[] = "Prompt 3: third in FIFO queue.";
constexpr char kAnswer3[] = "Answer 3: third turn done.";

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
        std::string tmpl = (fs::temp_directory_path() / "nexus-qburst-XXXXXX").string();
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
            auto candidate = base / ("nexus-qburst-" + std::to_string(attempt));
            if (fs::create_directory(candidate)) {
                path = std::move(candidate);
                return;
            }
        }
        throw std::runtime_error("cannot create queued-burst scratch directory");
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
    std::int64_t next_pid_ = 7100;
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

void require_full_transcript(const Desktop& desktop, std::uint64_t id, const char* context) {
    const auto* view = desktop.transcript(id);
    require(view && view->streaming_text().empty(), context);
    const auto& entries = view->committed_entries();
    require(entries.size() == 8, context);
    require(entries[0].kind == window::TranscriptEntryKind::Person && entries[0].text == kPrompt1, context);
    require(entries[1].kind == window::TranscriptEntryKind::Ai && entries[1].text == kPart1, context);
    require(entries[2].kind == window::TranscriptEntryKind::Notice && entries[2].text == kNotice, context);
    require(entries[3].kind == window::TranscriptEntryKind::Ai && entries[3].text == kPart2, context);
    require(entries[4].kind == window::TranscriptEntryKind::Person && entries[4].text == kPrompt2, context);
    require(entries[5].kind == window::TranscriptEntryKind::Ai && entries[5].text == kAnswer2, context);
    require(entries[6].kind == window::TranscriptEntryKind::Person && entries[6].text == kPrompt3, context);
    require(entries[7].kind == window::TranscriptEntryKind::Ai && entries[7].text == kAnswer3, context);
}

void test_queued_turn_burst_and_midturn_notice(const char* repo_root) {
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

    std::vector<int> sent_order;
    PerSessionMockHost host([&](const std::string& seat, std::string_view line) -> std::vector<std::string> {
        if (seat != "alpha") return {};
        if (line.find(kPrompt1) != std::string_view::npos) {
            sent_order.push_back(1);
            return {
                R"({"type":"stream_event","parent_tool_use_id":null,"event":{"type":"message_start","message":{"id":"burst-t1"}}})",
                std::string(R"({"type":"stream_event","parent_tool_use_id":null,"event":{"type":"content_block_delta","index":0,"delta":{"type":"text_delta","text":")") + kPart1 + R"("}}})",
            };
        }
        if (line.find(kPrompt2) != std::string_view::npos) {
            sent_order.push_back(2);
            return {
                R"({"type":"stream_event","parent_tool_use_id":null,"event":{"type":"message_start","message":{"id":"burst-t2"}}})",
                std::string(R"({"type":"stream_event","parent_tool_use_id":null,"event":{"type":"content_block_delta","index":0,"delta":{"type":"text_delta","text":")") + kAnswer2 + R"("}}})",
                R"({"type":"stream_event","parent_tool_use_id":null,"event":{"type":"content_block_stop","index":0}})",
                R"({"type":"stream_event","parent_tool_use_id":null,"event":{"type":"message_stop"}})",
                std::string(R"({"type":"result","subtype":"success","is_error":false,"result":")") + kAnswer2 + R"("})",
            };
        }
        if (line.find(kPrompt3) != std::string_view::npos) {
            sent_order.push_back(3);
            return {
                R"({"type":"stream_event","parent_tool_use_id":null,"event":{"type":"message_start","message":{"id":"burst-t3"}}})",
                std::string(R"({"type":"stream_event","parent_tool_use_id":null,"event":{"type":"content_block_delta","index":0,"delta":{"type":"text_delta","text":")") + kAnswer3 + R"("}}})",
                R"({"type":"stream_event","parent_tool_use_id":null,"event":{"type":"content_block_stop","index":0}})",
                R"({"type":"stream_event","parent_tool_use_id":null,"event":{"type":"message_stop"}})",
                std::string(R"({"type":"result","subtype":"success","is_error":false,"result":")") + kAnswer3 + R"("})",
            };
        }
        return {};
    });

    bus::ManualClock clock;
    engine::EngineConfig config;
    config.state_dir = state.path.string();
    config.game_dir = repo_root;
    config.day1_bridge_nova_clis = false;
    config.server_guid = "0193a6f2-4c1e-7d3b-9a52-61f0c8e2b7dd";
    config.clock_override = &clock;
    config.driver_process_host_override = &host;
    config.local_roster_window = true;

    std::uint64_t alpha_id = 0;
    {
        engine::UnifiedServerEngine server(config);
        const auto opening = server.open();
        if (!opening.ok()) throw std::runtime_error("fresh server: " + opening.what);
        Desktop desktop(server, config);

        const auto alpha = desktop.tab("alpha");
        alpha_id = alpha.session_id;
        const std::string alpha_sid = std::to_string(alpha_id);
        require(alpha_id != 0, "alpha has a valid primary session");

        // 1. Submit prompt 1 and observe partial 8-byte streaming text while turn 1 stays open.
        desktop.type_and_submit(alpha, kPrompt1);
        require(desktop.pump_until([&] {
                    const auto* st = desktop.transcript(alpha_id);
                    const auto* drv = server.drivers().session(alpha_sid);
                    return drv && drv->open_turn == 1 && st && is_visible_stream_prefix(st->streaming_text(), kPart1);
                }),
                "turn 1 opened and displayed partial streaming text");
        require(sent_order == std::vector<int>({1}), "only prompt 1 dispatched initially");

        // 2. Rapidly submit prompt 2 and prompt 3 while turn 1 is still open -> strict FIFO queue.
        desktop.type_and_submit(alpha, kPrompt2);
        desktop.type_and_submit(alpha, kPrompt3);
        require(desktop.pump_until([&] {
                    const auto* drv = server.drivers().session(alpha_sid);
                    return drv && drv->queue.size() == 2;
                }),
                "prompt 2 and prompt 3 queued while turn 1 remained open");
        const auto* queued = server.drivers().session(alpha_sid);
        require(queued && queued->open_turn == 1 && queued->queue.size() == 2 &&
                    queued->queue[0].text == kPrompt2 && queued->queue[1].text == kPrompt3,
                "queued prompts preserved strict FIFO order [prompt 2, prompt 3]");
        require(sent_order == std::vector<int>({1}),
                "queued prompts did not dispatch while turn 1 was still open");

        // 3. Inject mid-turn notice, then complete turn 1 with " part two" + Done.
        require(server.drivers().append_mid_turn_notice(alpha_sid, kNotice).is_ok(),
                "append mid-turn notice while turn 1 is open");
        host.enqueue_stdout("alpha", std::string(R"({"type":"stream_event","parent_tool_use_id":null,"event":{"type":"content_block_delta","index":0,"delta":{"type":"text_delta","text":")") + kPart2 + R"("}}})");
        host.enqueue_stdout("alpha", R"({"type":"stream_event","parent_tool_use_id":null,"event":{"type":"content_block_stop","index":0}})");
        host.enqueue_stdout("alpha", R"({"type":"stream_event","parent_tool_use_id":null,"event":{"type":"message_stop"}})");
        host.enqueue_stdout("alpha", std::string(R"({"type":"result","subtype":"success","is_error":false,"result":")") + kTurn1Full + R"("})");

        // Turn 1 settles -> prompt 2 drains -> completes -> prompt 3 drains -> completes.
        require(desktop.pump_until([&] {
                    const auto* drv = server.drivers().session(alpha_sid);
                    const auto* view = desktop.transcript(alpha_id);
                    return drv && drv->open_turn == 0 && drv->next_turn == 4 && drv->queue.empty() &&
                           view && view->streaming_text().empty() &&
                           view->committed_entries().size() == 8;
                }),
                "all 3 turns drained in FIFO order and settled in window transcript");

        require(sent_order == std::vector<int>({1, 2, 3}),
                "driver received prompts in exact FIFO order [1, 2, 3]");
        require(host.spawned_specs().size() == 1, "single alpha driver handled all 3 turns");
        require_full_transcript(desktop, alpha_id,
                                "live transcript matches exact [prompt1, part1, notice, part2, prompt2, answer2, prompt3, answer3] order");
    }

    // 4. Reopen server + desktop window on the same state_dir: all 3 turns + notice persist with zero replay.
    {
        engine::UnifiedServerEngine server(config);
        const auto opening = server.open();
        if (!opening.ok()) throw std::runtime_error("reopened server: " + opening.what);
        Desktop desktop(server, config);

        const auto alpha = desktop.tab("alpha");
        require(alpha.session_id == alpha_id, "reopened roster retained alpha session identity");
        desktop.select(alpha);

        require_full_transcript(desktop, alpha_id,
                                "reopened window transcript preserved all 3 turns and mid-turn notice in exact order");
        const auto* durable = server.drivers().session(std::to_string(alpha_id));
        require(durable && durable->open_turn == 0 && durable->next_turn == 4 &&
                    durable->queue.empty() && durable->transcript.size() == 8,
                "reopened driver store preserved all 8 transcript items and empty queue");
        require(sent_order == std::vector<int>({1, 2, 3}) && host.spawned_specs().size() == 1,
                "reopen did not replay any of the 3 prompts");
    }
}

}  // namespace

int main(int argc, char** argv) {
    try {
        require(argc == 2, "expected the Nexus source root");
        test_queued_turn_burst_and_midturn_notice(argv[1]);
        std::cout << "desktop queued turn burst and mid-turn notice: 4/4 phases passed\n";
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
}

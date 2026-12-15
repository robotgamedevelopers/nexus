#include "app/engine/engine.h"

#include <chrono>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <stdexcept>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace {

using namespace nexus::app;
namespace ci = nexus::core::interface;
namespace fs = std::filesystem;

constexpr char kPrompt[] = "Which fixture did I select?";
constexpr char kPrefix[] = "You selected ";
constexpr char kAnswer[] = "You selected beta.";

void require(bool ok, const char* message) {
    if (!ok) throw std::runtime_error(message);
}

class Scratch {
public:
    Scratch() {
        const auto base = fs::temp_directory_path();
        const auto stamp = std::chrono::steady_clock::now().time_since_epoch().count();
        for (unsigned attempt = 0; attempt < 64; ++attempt) {
            auto candidate = base / ("nexus-first-turn-" + std::to_string(stamp) + "-" +
                                     std::to_string(attempt));
            if (fs::create_directory(candidate)) {
                path = std::move(candidate);
                return;
            }
        }
        throw std::runtime_error("cannot create first-turn scratch directory");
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
    require(static_cast<bool>(out), "cannot write synthetic roster");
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
        require(window_.window_sync()->ready(), "desktop WindowSync became ready");
    }
    ~Desktop() { server_.stop_sync_channel(); }

    void pump() {
        for (unsigned round = 0; round < 8; ++round) {
            server_.pump_sync();
            require(window_.render_surface_rgba("game/sprint/dashboard.star", "build_sprint_dashboard",
                                                "", ++frame_, 640, 360, rgba_, 1.0f, nullptr, true).ok(),
                    "render desktop frame");
        }
    }

    window::TabState tab(std::string_view title) const {
        for (const auto& tab : window_.shell().tab_strip().tabs()) {
            if (tab.group == window::TabGroup::Ai && tab.title == title) return tab;
        }
        throw std::runtime_error("configured AI tab did not appear");
    }

    void select(const window::TabState& tab) {
        auto& shell = window_.shell();
        require(shell.select_tab(tab.tab_id, 0).is_ok(), "select configured beta tab");

        pump();
        require(shell.focused_composer_session() == tab.session_id, "beta composer owns focus");
    }

    void type_and_submit(const window::TabState& tab) {
        auto& shell = window_.shell();
        select(tab);
        ci::Input text;
        text.kind = ci::InputKind::text;
        text.text = kPrompt;
        window_.route_input(text);
        require(shell.draft_for_session(tab.session_id).text == kPrompt, "typed text reached beta draft");
        ci::Input enter;
        enter.kind = ci::InputKind::key_down;
        enter.key_sym = 13;
        window_.route_input(enter);
        pump();
        require(shell.draft_for_session(tab.session_id).text.empty(), "accepted command cleared beta draft");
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

void require_completed(const Desktop& desktop, std::uint64_t id) {
    const auto* view = desktop.transcript(id);
    require(view && view->streaming_text().empty(), "completed answer left the streaming row");
    const auto& entries = view->committed_entries();
    require(entries.size() == 2 && entries[0].kind == window::TranscriptEntryKind::Person &&
                entries[0].text == kPrompt && entries[1].kind == window::TranscriptEntryKind::Ai &&
                entries[1].closed && entries[1].text == kAnswer,
            "beta transcript contains exactly one prompt and one completed answer");
}

void test_first_turn(const char* repo_root) {
    Scratch state;
    const auto config_dir = state.path / "nexus-config";
    fs::create_directory(config_dir);
    write_fixture(config_dir / "accounts.json",
                  R"({"version":3,"owner":"pat","accounts":[{"name":"fixture","provider":"claude","billing":"subscription"}]})");
    // Select the fixture's admin seat so its mock launch specification has no platform wall wrapper.
    write_fixture(config_dir / "ais.json",
                  R"({"version":2,"ais":[{"name":"alpha","accounts":["fixture"],"admin":false},{"name":"beta","accounts":["fixture"],"admin":true}]})");
    const auto binary = (state.path.root_path() / "fixture/bin/claude").generic_string();
    write_fixture(config_dir / "driver-launch.json",
                  R"({"version":1,"binaries":{"claude":")" + binary + R"("}})");

    unsigned sends = 0;
    drivers::MockProcessHost host([&](std::string_view line) -> std::vector<std::string> {
        // Only the injected in-memory host receives the synthetic Claude wire messages.
        if (line.find(kPrompt) == std::string_view::npos) return {};
        ++sends;
        return {
            R"({"type":"stream_event","parent_tool_use_id":null,"event":{"type":"message_start","message":{"id":"fixture-message"}}})",
            R"({"type":"stream_event","parent_tool_use_id":null,"event":{"type":"content_block_delta","index":0,"delta":{"type":"text_delta","text":"You selected "}}})",
        };
    });
    bus::ManualClock clock;
    engine::EngineConfig config;
    config.state_dir = state.path.string();
    config.roster_selection_path = (state.path / "desktop-selection.bin").string();
    config.game_dir = repo_root;
    config.day1_bridge_nova_clis = false;
    config.server_guid = "0193a6f2-4c1e-7d3b-9a52-61f0c8e2b7a9";
    config.clock_override = &clock;
    config.driver_process_host_override = &host;
    config.local_roster_window = true;
    std::uint64_t beta_id = 0;
    {
        engine::UnifiedServerEngine server(config);
        const auto opening = server.open();
        if (!opening.ok()) throw std::runtime_error("fresh server: " + opening.what);
        Desktop desktop(server, config);
        const auto alpha = desktop.tab("alpha");
        const auto beta = desktop.tab("beta");
        beta_id = beta.session_id;
        require(alpha.session_id && beta_id && alpha.session_id != beta_id,
                "both roster tabs have distinct primary sessions");
        const auto* before = server.drivers().session(std::to_string(beta_id));
        require(before && before->transcript.empty() && !before->driver_alive &&
                    host.spawned_specs().empty(), "fresh roster provisioned an idle beta primary");

        desktop.type_and_submit(beta);
        require(sends == 1 && host.spawned_specs().size() == 1, "one input produced one mock launch and one prompt");
        const auto& launch = host.spawned_specs().front();
        require(!launch.argv.empty() && launch.argv.front() == binary &&
                    launch.cwd == (state.path / "work/beta").string(),
                "launch specification belongs to selected beta");
        // A busy tick can exhaust its polling budget before reaching beta.
        // Keep the completion off the wire until the window shows the prefix.
        const auto* stream = desktop.transcript(beta_id);
        for (unsigned attempt = 0; attempt < 8 && (!stream || stream->streaming_text().empty()); ++attempt) {
            desktop.pump();
            stream = desktop.transcript(beta_id);
        }
        require(stream && stream->streaming_text() == kPrefix, "beta displayed the partial answer before completion");

        host.enqueue_stdout_all(R"({"type":"stream_event","parent_tool_use_id":null,"event":{"type":"content_block_delta","index":0,"delta":{"type":"text_delta","text":"beta."}}})");
        host.enqueue_stdout_all(R"({"type":"stream_event","parent_tool_use_id":null,"event":{"type":"content_block_stop","index":0}})");
        host.enqueue_stdout_all(R"({"type":"stream_event","parent_tool_use_id":null,"event":{"type":"message_stop"}})");
        host.enqueue_stdout_all(R"({"type":"result","subtype":"success","is_error":false,"result":"You selected beta."})");
        desktop.pump();
        require_completed(desktop, beta_id);
        const auto* other = desktop.transcript(alpha.session_id);
        require(!other || (other->committed_entries().empty() && other->streaming_text().empty()),
                "alpha transcript stayed empty");
    }
    {
        engine::UnifiedServerEngine server(config);
        const auto opening = server.open();
        if (!opening.ok()) throw std::runtime_error("reopened server: " + opening.what);
        {
            Desktop desktop(server, config);
            const auto beta = desktop.tab("beta");
            require(beta.session_id == beta_id, "reopened roster retained beta's session identity");
            require(desktop.selected_session() == beta_id, "reopened desktop restored the selected composer");
            require_completed(desktop, beta_id);
        }
        require(!server.server_sync(), "disconnect released the window transport");
        server.pump_sync();
        const auto* durable = server.drivers().session(std::to_string(beta_id));
        require(durable && durable->open_turn == 0 && durable->next_turn == 2 &&
                    durable->transcript.size() == 2 && durable->transcript[0].text == kPrompt &&
                    durable->transcript[1].text == kAnswer,
                "reopened driver store retained the completed first turn");
        require(sends == 1 && host.spawned_specs().size() == 1, "reopen did not replay the first prompt");
    }
}

}  // namespace

int main(int argc, char** argv) {
    try {
        require(argc == 2, "expected the Nexus source root");
        test_first_turn(argv[1]);
        std::cout << "desktop first turn streamed, settled, and survived reopen\n";
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
}

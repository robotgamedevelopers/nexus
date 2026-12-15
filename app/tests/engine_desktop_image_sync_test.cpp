// Standalone behavioral acceptance test: Mock Desktop Image/Blob Sync + Render
// + Reconnect & Reopen Fixture.
// Verifies end-to-end (mock-only via EngineConfig::driver_process_host_override):
//   1. Boot desktop server + window shell with alpha, persist & publish synthetic valid PNG blobs
//      (plus a corrupt blob to exercise refusal handling), complete turn 1 via desktop composer,
//      and verify WindowShell::sync_from_engine receives the synced blobs over kChannelBlob,
//      transitions valid slots to ReplyImageState::Shown (and corrupt slot to Refused), and
//      render_active_frame / render_surface_rgba succeed with zero arena overflow.
//   2. Mid-session window disconnect + reconnect: synced image records and settled transcript
//      both recover cleanly with zero duplicates and zero prompt replay.
//   3. Full server + desktop reopen on the same state_dir: persisted image blobs and settled
//      transcript survive verbatim with zero leaks and zero prompt replay.
#include "app/engine/engine.h"
#include "desktop_stream_wait.h"

#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <stdexcept>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#if !defined(_WIN32)
#include <unistd.h>
#endif

namespace {

using namespace nexus::app;
namespace ci = nexus::core::interface;
namespace fs = std::filesystem;

int g_checks = 0;

void require(bool ok, const char* message) {
    ++g_checks;
    if (!ok) throw std::runtime_error(message);
}

class Scratch {
public:
    Scratch() {
        const auto base = fs::temp_directory_path();
#if !defined(_WIN32)
        std::string tmpl = (base / "nexus-img-sync-XXXXXX").string();
        std::vector<char> buf(tmpl.begin(), tmpl.end());
        buf.push_back('\0');
        char* made = ::mkdtemp(buf.data());
        require(made != nullptr, "cannot create mkdtemp scratch directory");
        path = made;
#else
        path = base / "nexus-img-sync-win";
        fs::create_directories(path);
#endif
    }
    ~Scratch() {
        std::error_code error;
        if (!path.empty()) fs::remove_all(path, error);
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

std::string json_escape(std::string_view s) {
    std::string out;
    out.reserve(s.size() + 16u);
    for (char c : s) {
        if (c == '\\') out += "\\\\";
        else if (c == '"') out += "\\\"";
        else if (c == '\n') out += "\\n";
        else out.push_back(c);
    }
    return out;
}

std::vector<std::uint8_t> make_synthetic_png(std::uint32_t width, std::uint32_t height,
                                             std::size_t total_size) {
    require(total_size >= 33u, "synthetic PNG size must cover signature + IHDR");
    std::vector<std::uint8_t> out(total_size, 0u);
    const std::uint8_t sig[8] = {0x89u, 'P', 'N', 'G', 0x0Du, 0x0Au, 0x1Au, 0x0Au};
    for (std::size_t i = 0; i < 8u; ++i) out[i] = sig[i];
    out[8] = 0u;
    out[9] = 0u;
    out[10] = 0u;
    out[11] = 13u;
    out[12] = 'I';
    out[13] = 'H';
    out[14] = 'D';
    out[15] = 'R';
    out[16] = static_cast<std::uint8_t>((width >> 24) & 0xFFu);
    out[17] = static_cast<std::uint8_t>((width >> 16) & 0xFFu);
    out[18] = static_cast<std::uint8_t>((width >> 8) & 0xFFu);
    out[19] = static_cast<std::uint8_t>(width & 0xFFu);
    out[20] = static_cast<std::uint8_t>((height >> 24) & 0xFFu);
    out[21] = static_cast<std::uint8_t>((height >> 16) & 0xFFu);
    out[22] = static_cast<std::uint8_t>((height >> 8) & 0xFFu);
    out[23] = static_cast<std::uint8_t>(height & 0xFFu);
    out[24] = 8u;
    out[25] = 6u;
    for (std::size_t i = 33u; i < total_size; ++i) {
        out[i] = static_cast<std::uint8_t>((i * 37u + width + height) & 0xFFu);
    }
    return out;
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

    void pump(unsigned rounds = 10) {
        for (unsigned round = 0; round < rounds; ++round) {
            server_.pump_sync();
            require(window_.render_surface_rgba("game/sprint/dashboard.star", "build_sprint_dashboard",
                                                "", ++frame_, 640, 360, rgba_, 1.0f, nullptr, true).ok(),
                    "render desktop frame");
        }
    }

    window::TabState tab(std::string_view title) const {
        for (const auto& t : window_.shell().tab_strip().tabs()) {
            if (t.group == window::TabGroup::Ai && t.title == title) return t;
        }
        throw std::runtime_error("configured AI tab did not appear: " + std::string(title));
    }

    void select(const window::TabState& t) {
        auto& sh = window_.shell();
        require(sh.select_tab(t.tab_id, 0).is_ok(), "select AI tab");
        pump();
        require(sh.focused_composer_session() == t.session_id, "selected AI composer owns focus");
    }

    void type_and_submit(const window::TabState& t, std::string_view prompt) {
        auto& sh = window_.shell();
        select(t);
        ci::Input text;
        text.kind = ci::InputKind::text;
        text.text = std::string(prompt);
        window_.route_input(text);
        require(sh.draft_for_session(t.session_id).text == prompt, "typed text reached draft");
        ci::Input enter;
        enter.kind = ci::InputKind::key_down;
        enter.key_sym = 13;
        window_.route_input(enter);
        pump();
        require(sh.draft_for_session(t.session_id).text.empty(), "accepted command cleared draft");
    }

    void verify_render_clean() {
        const auto frame = window_.shell().render_active_frame(++frame_, window_.window_sync());
        require(!frame.arena_overflow, "render_active_frame must not overflow arena");
        require(!frame.locked, "render_active_frame must not be locked");
        require(!frame.content_blanked, "render_active_frame must not blank content");
        require(frame.node_count > 0u, "render_active_frame produced layout nodes");
        require(frame.cmd_count > 0u, "render_active_frame produced draw commands");
    }

    const window::SessionTranscript* transcript(std::uint64_t id) const {
        return window_.shell().find_transcript_for_session(id);
    }

    window::WindowShell& shell() { return window_.shell(); }
    const window::WindowShell& shell() const { return window_.shell(); }
    sync::WindowSync* window_sync() { return window_.window_sync(); }

private:
    engine::UnifiedServerEngine& server_;
    sync::MemoryChannelPair link_;
    engine::UnifiedWindowEngine window_;
    std::vector<std::uint8_t> rgba_;
    std::uint64_t frame_ = 0;
};

void emit_stream_delta(drivers::MockProcessHost& host, std::string_view chunk) {
    host.enqueue_stdout_all(
        R"({"type":"stream_event","parent_tool_use_id":null,"event":{"type":"content_block_delta","index":0,"delta":{"type":"text_delta","text":")" +
        json_escape(chunk) + R"("}}})");
}

void emit_turn_finish(drivers::MockProcessHost& host, std::string_view full_answer) {
    host.enqueue_stdout_all(
        R"({"type":"stream_event","parent_tool_use_id":null,"event":{"type":"content_block_stop","index":0}})");
    host.enqueue_stdout_all(
        R"({"type":"stream_event","parent_tool_use_id":null,"event":{"type":"message_stop"}})");
    host.enqueue_stdout_all(
        R"({"type":"result","subtype":"success","is_error":false,"result":")" +
        json_escape(full_answer) + R"("})");
}

void verify_shown_image(Desktop& desktop,
                        const std::string& key,
                        const std::string& blob_id,
                        std::uint32_t expected_w,
                        std::uint32_t expected_h,
                        const std::vector<std::uint8_t>& expected_bytes) {
    const auto* slot = desktop.shell().image_cache().find(key);
    require(slot != nullptr, "expected image slot in ReplyImageCache");
    require(slot->state == window::ReplyImageState::Shown, "image slot reached Shown state");
    require(slot->refusal_reason.empty(), "shown image slot has empty refusal_reason");
    require(slot->header.format == window::ImageFormat::Png, "image slot decoded PNG format");
    require(slot->header.width_px == expected_w, "image slot width matches synthetic PNG");
    require(slot->header.height_px == expected_h, "image slot height matches synthetic PNG");
    require(slot->original_bytes == expected_bytes, "image slot original_bytes match byte-for-byte");

    const auto synced_blob = desktop.window_sync()->get_blob(blob_id);
    require(synced_blob.has_value(), "WindowSync holds synced blob by blob_id");
    require(*synced_blob == expected_bytes, "WindowSync blob bytes match byte-for-byte");
}

void verify_transcript_settled(const Desktop& desktop,
                               std::uint64_t sid,
                               std::string_view expected_prompt,
                               std::string_view expected_reply) {
    const auto* view = desktop.transcript(sid);
    require(view != nullptr, "alpha transcript exists");
    require(view->streaming_text().empty(), "streaming text cleared after turn finish");
    const auto& entries = view->committed_entries();
    require(entries.size() == 2u, "exact 2 committed transcript entries (Person + Ai)");
    require(entries[0].kind == window::TranscriptEntryKind::Person, "entry 0 is Person");
    require(entries[0].text == expected_prompt, "entry 0 matches prompt verbatim");
    require(entries[1].kind == window::TranscriptEntryKind::Ai && entries[1].closed,
            "entry 1 is closed Ai");
    require(entries[1].text == expected_reply, "entry 1 matches reply verbatim");
}

void run_image_sync_test(const char* repo_root) {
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

    const auto png1 = make_synthetic_png(64u, 48u, 4096u);
    const auto png2 = make_synthetic_png(128u, 96u, 1024u);
    const std::vector<std::uint8_t> corrupt_blob = {'n', 'o', 't', '-', 'a', '-', 'p', 'n', 'g'};

    const std::string prompt1 = "Render the synthetic telemetry plots.";
    const std::string reply_part1 = "Generated both telemetry plots ";
    const std::string reply_part2 = "and attached them for review.";
    const std::string full_reply = reply_part1 + reply_part2;

    unsigned sends = 0;
    drivers::MockProcessHost host([&](std::string_view line) -> std::vector<std::string> {
        if (line.find("\"type\":\"user\"") == std::string_view::npos &&
            line.find(prompt1) == std::string_view::npos) {
            return {};
        }
        const unsigned idx = sends++;
        return {
            R"({"type":"stream_event","parent_tool_use_id":null,"event":{"type":"message_start","message":{"id":"m-)" +
            std::to_string(idx) + R"("}}})",
        };
    });

    bus::ManualClock clock;
    engine::EngineConfig config;
    config.state_dir = state.path.string();
    config.game_dir = repo_root;
    config.repo_root = repo_root;
    config.day1_bridge_nova_clis = false;
    config.server_guid = "0193a6f2-4c1e-7d3b-9a52-61f0c8e2b7ee";
    config.clock_override = &clock;
    config.driver_process_host_override = &host;
    config.local_roster_window = true;

    std::uint64_t alpha_sid = 0;

    // --- Phase 1: Initial boot, persist + publish blobs, turn 1, image sync, render, reconnect ---
    {
        engine::UnifiedServerEngine server(config);
        require(server.open().ok(), "open UnifiedServerEngine");

        // Persist blobs in server store so they survive full server reopen
        const auto persist_st = server.store().transact([&](store::Transaction& tx) {
            auto s1 = tx.put("kv", "alpha-img-1", png1);
            if (!s1.is_ok()) return s1;
            return tx.put("kv", "alpha-img-2", png2);
        });
        require(persist_st.is_ok(), "persist synthetic PNG blobs in server store");

        {
            Desktop desktop(server, config);
            require(server.server_sync()->put_blob("blob-alpha-1", store::ByteSpan(png1)).is_ok(),
                    "publish blob-alpha-1");
            require(server.server_sync()->put_blob("blob-alpha-2", store::ByteSpan(png2)).is_ok(),
                    "publish blob-alpha-2");
            require(server.server_sync()->put_blob("blob-corrupt", store::ByteSpan(corrupt_blob)).is_ok(),
                    "publish blob-corrupt");

            const auto alpha = desktop.tab("alpha");
            alpha_sid = alpha.session_id;
            require(alpha_sid != 0u, "alpha tab has non-zero session_id");

            // Submit turn 1 via desktop composer
            desktop.type_and_submit(alpha, prompt1);
            require(sends == 1u, "turn 1 prompt sent once");
            require(host.spawned_specs().size() == 1u, "mock driver spawned once for turn 1");

            // Stream partial reply and verify visible prefix
            emit_stream_delta(host, reply_part1);
            const window::SessionTranscript* st = nullptr;
            for (unsigned attempt = 0; attempt < 32; ++attempt) {
                desktop.pump(2);
                st = desktop.transcript(alpha_sid);
                if (st && test::is_visible_stream_prefix(st->streaming_text(), reply_part1)) break;
            }
            require(st != nullptr, "streaming transcript present during partial stream");
            require(test::is_visible_stream_prefix(st->streaming_text(), reply_part1),
                    "open stream shows visible prefix of reply_part1");

            // Request images while turn is active + finish turn
            desktop.shell().image_cache().want("alpha:plot1", "/tmp/plot1.png",
                                               "blob-alpha-1", "synthetic plot 1", 1u);
            desktop.shell().image_cache().want("alpha:plot2", "/tmp/plot2.png",
                                               "blob-alpha-2", "synthetic plot 2", 1u);

            emit_stream_delta(host, reply_part2);
            emit_turn_finish(host, full_reply);
            desktop.pump(20);

            // Verify both valid images synced cleanly over kChannelBlob
            verify_shown_image(desktop, "alpha:plot1", "blob-alpha-1", 64u, 48u, png1);
            verify_shown_image(desktop, "alpha:plot2", "blob-alpha-2", 128u, 96u, png2);
            require(desktop.shell().image_cache().held_bytes() == png1.size() + png2.size(),
                    "ReplyImageCache held_bytes matches sum of both PNGs");
            require(desktop.shell().image_cache().in_flight_count() == 0u,
                    "no image fetches left in flight");

            // Exercise corrupt/unparseable blob refusal cleanly
            desktop.shell().image_cache().want("alpha:corrupt", "/tmp/corrupt.png",
                                               "blob-corrupt", "corrupt image", 2u);
            desktop.pump(12);
            const auto* bad = desktop.shell().image_cache().find("alpha:corrupt");
            require(bad != nullptr, "corrupt slot tracked in ReplyImageCache");
            require(bad->state == window::ReplyImageState::Refused,
                    "corrupt image payload transitions to Refused");
            require(!bad->refusal_reason.empty(), "corrupt image refusal carries reason");
            require(bad->original_bytes.empty(), "corrupt image holds zero bytes");

            desktop.verify_render_clean();
            verify_transcript_settled(desktop, alpha_sid, prompt1, full_reply);
        }

        // --- Phase 2: Mid-session window disconnect + reconnect ---
        {
            Desktop reconnected(server, config);
            require(server.server_sync()->put_blob("blob-alpha-1", store::ByteSpan(png1)).is_ok(),
                    "re-publish blob-alpha-1 on reconnected channel");
            require(server.server_sync()->put_blob("blob-alpha-2", store::ByteSpan(png2)).is_ok(),
                    "re-publish blob-alpha-2 on reconnected channel");

            const auto alpha = reconnected.tab("alpha");
            require(alpha.session_id == alpha_sid, "reconnected alpha keeps same session_id");
            reconnected.select(alpha);

            reconnected.shell().image_cache().want("alpha:plot1", "/tmp/plot1.png",
                                                   "blob-alpha-1", "synthetic plot 1", 1u);
            reconnected.shell().image_cache().want("alpha:plot2", "/tmp/plot2.png",
                                                   "blob-alpha-2", "synthetic plot 2", 1u);
            reconnected.pump(20);

            verify_shown_image(reconnected, "alpha:plot1", "blob-alpha-1", 64u, 48u, png1);
            verify_shown_image(reconnected, "alpha:plot2", "blob-alpha-2", 128u, 96u, png2);
            reconnected.verify_render_clean();
            verify_transcript_settled(reconnected, alpha_sid, prompt1, full_reply);
            require(sends == 1u && host.spawned_specs().size() == 1u,
                    "reconnect did not replay prompt or respawn driver");
        }
    }

    // --- Phase 3: Full server + desktop reopen on same state_dir ---
    {
        unsigned reopened_sends = 0;
        drivers::MockProcessHost reopened_host([&](std::string_view) -> std::vector<std::string> {
            ++reopened_sends;
            return {};
        });
        engine::EngineConfig reopened_cfg = config;
        reopened_cfg.driver_process_host_override = &reopened_host;

        engine::UnifiedServerEngine reopened_server(reopened_cfg);
        require(reopened_server.open().ok(), "reopen UnifiedServerEngine");

        // Load persisted PNG blobs from store and publish onto reopened sync channel
        const auto rec1 = reopened_server.store().get("kv", "alpha-img-1");
        const auto rec2 = reopened_server.store().get("kv", "alpha-img-2");
        require(rec1.has_value(), "load persisted png1 from store after reopen");
        require(rec2.has_value(), "load persisted png2 from store after reopen");
        require(rec1->value == png1, "persisted png1 survived server reopen verbatim");
        require(rec2->value == png2, "persisted png2 survived server reopen verbatim");

        Desktop reopened(reopened_server, reopened_cfg);
        require(reopened_server.server_sync()->put_blob("blob-alpha-1", store::ByteSpan(rec1->value)).is_ok(),
                "publish persisted blob-alpha-1 after reopen");
        require(reopened_server.server_sync()->put_blob("blob-alpha-2", store::ByteSpan(rec2->value)).is_ok(),
                "publish persisted blob-alpha-2 after reopen");

        const auto alpha = reopened.tab("alpha");
        require(alpha.session_id == alpha_sid, "reopened alpha keeps same session_id");
        reopened.select(alpha);

        reopened.shell().image_cache().want("alpha:plot1", "/tmp/plot1.png",
                                            "blob-alpha-1", "synthetic plot 1", 1u);
        reopened.shell().image_cache().want("alpha:plot2", "/tmp/plot2.png",
                                            "blob-alpha-2", "synthetic plot 2", 1u);
        reopened.pump(20);

        verify_shown_image(reopened, "alpha:plot1", "blob-alpha-1", 64u, 48u, png1);
        verify_shown_image(reopened, "alpha:plot2", "blob-alpha-2", 128u, 96u, png2);
        reopened.verify_render_clean();
        verify_transcript_settled(reopened, alpha_sid, prompt1, full_reply);

        require(reopened_sends == 0u && reopened_host.spawned_specs().empty(),
                "full reopen must not replay prompt or spawn driver");
        require(sends == 1u && host.spawned_specs().size() == 1u,
                "total prompt sends across session + reconnect + reopen == 1");
    }
}

}  // namespace

int main(int argc, char** argv) {
    try {
        require(argc == 2, "expected the Nexus source root");
        run_image_sync_test(argv[1]);
        std::cout << "app_engine_desktop_image_sync_test: PASS (" << g_checks << " checks)\n";
        return 0;
    } catch (const std::exception& ex) {
        std::cerr << "app_engine_desktop_image_sync_test: FAIL: " << ex.what() << "\n";
        return 1;
    }
}

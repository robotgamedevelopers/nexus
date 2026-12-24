#include "desktop_test_harness.h"

#include <cstddef>
#include <cstdint>
#include <iostream>
#include <stdexcept>
#include <string>
#include <string_view>
#include <vector>

namespace {

using namespace nexus::app;
namespace ci = nexus::core::interface;
namespace test = nexus::app::test;

constexpr char kTurn1Prompt[] = "Turn 1 from Window A: render telemetry plot 1.";
constexpr char kTurn1Partial[] = "Plot 1 rendered ";
constexpr char kTurn1Suffix[] = "cleanly.";
constexpr char kTurn1Full[] = "Plot 1 rendered cleanly.";

constexpr char kTurn2Prompt[] = "Turn 2 from Window B: render telemetry plot 2.";
constexpr char kTurn2Partial[] = "Plot 2 rendered ";
constexpr char kTurn2Suffix[] = "cleanly.";
constexpr char kTurn2Full[] = "Plot 2 rendered cleanly.";

std::vector<std::uint8_t> make_synthetic_png(std::uint32_t width, std::uint32_t height,
                                             std::size_t total_size) {
    test::require(total_size >= 33u, "synthetic PNG size must cover signature + IHDR");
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

sync::ServerOptions make_server_options() {
    sync::ServerOptions options;
    options.expose_kind = [](std::string_view kind) {
        return kind == "roster" || kind == sync::kKindSessionCursor ||
               kind == sync::kKindSessionStatus || kind == sync::kKindSessionTranscript ||
               kind == sync::kKindSessionPromptQueue || kind == sync::kKindSessionName;
    };
    return options;
}

class WindowPeer {
public:
    explicit WindowPeer(const engine::EngineConfig& config) : window_(config) {}

    template <class Channel>
    void open(Channel& channel) {
        test::require(window_.open(&channel).ok(), "open UnifiedWindowEngine peer");
    }

    bool ready() {
        return window_.window_sync() && window_.window_sync()->ready();
    }

    void render_frame() {
        test::require(window_.render_surface_rgba("scripts/sprint/dashboard.star", "build_sprint_dashboard",
                                                  "", ++frame_, 640, 360, rgba_, 1.0f, nullptr, true).ok(),
                      "render window peer RGBA frame");
    }

    void verify_render_clean() {
        const auto frame = window_.shell().render_active_frame(++frame_, window_.window_sync());
        test::require(!frame.arena_overflow && !frame.locked && !frame.content_blanked &&
                          frame.node_count > 0u && frame.cmd_count > 0u,
                      "render_active_frame clean on window peer");
    }

    window::TabState tab(std::string_view title) const {
        for (const auto& t : window_.shell().tab_strip().tabs()) {
            if (t.group == window::TabGroup::Ai && t.title == title) return t;
        }
        throw std::runtime_error("configured AI tab did not appear: " + std::string(title));
    }

    template <class PumpFn>
    void select(const window::TabState& t, PumpFn&& pump_all) {
        test::require(window_.shell().select_tab(t.tab_id, 0).is_ok(), "select AI tab on window peer");
        pump_all();
        test::require(window_.shell().focused_composer_session() == t.session_id,
                      "selected AI tab composer owns focus on window peer");
    }

    template <class PumpFn>
    void type_and_submit(const window::TabState& t, std::string_view prompt, PumpFn&& pump_all) {
        ci::Input text;
        text.kind = ci::InputKind::text;
        text.text = std::string(prompt);
        window_.route_input(text);
        test::require(window_.shell().draft_for_session(t.session_id).text == prompt,
                      "typed text reached window peer draft");
        ci::Input enter;
        enter.kind = ci::InputKind::key_down;
        enter.key_sym = 13u;
        nexus::app::test::send_with_enter(window_, enter);
        pump_all();
        test::require(window_.shell().draft_for_session(t.session_id).text.empty(),
                      "accepted command cleared draft on window peer");
    }

    void verify_shown_image(const std::string& key,
                            const std::string& blob_id,
                            std::uint32_t expected_w,
                            std::uint32_t expected_h,
                            const std::vector<std::uint8_t>& expected_bytes,
                            const char* label) {
        const auto* slot = window_.shell().image_cache().find(key);
        test::require(slot != nullptr &&
                          slot->state == window::ReplyImageState::Shown &&
                          slot->refusal_reason.empty() &&
                          slot->header.format == window::ImageFormat::Png &&
                          slot->header.width_px == expected_w &&
                          slot->header.height_px == expected_h &&
                          slot->original_bytes == expected_bytes,
                      label);
        const auto synced_blob = window_.window_sync()->get_blob(blob_id);
        test::require(synced_blob.has_value() && *synced_blob == expected_bytes, label);
    }

    window::WindowShell& shell() { return window_.shell(); }
    const window::SessionTranscript* transcript(std::uint64_t sid) const {
        return window_.shell().find_transcript_for_session(sid);
    }

private:
    engine::UnifiedWindowEngine window_;
    std::vector<std::uint8_t> rgba_;
    std::uint64_t frame_ = 0;
};

struct TranscriptSnapshot {
    window::TranscriptEntryKind kind;
    bool closed = false;
    std::string text;
};

std::vector<TranscriptSnapshot> snapshot_transcript(const window::SessionTranscript* tx) {
    test::require(tx != nullptr && tx->streaming_text().empty(), "settled transcript exists");
    std::vector<TranscriptSnapshot> out;
    out.reserve(tx->committed_entries().size());
    for (const auto& entry : tx->committed_entries()) {
        out.push_back(TranscriptSnapshot{entry.kind, entry.closed, entry.text});
    }
    return out;
}

void verify_transcript_matches(const window::SessionTranscript* tx,
                               const std::vector<TranscriptSnapshot>& expected,
                               const char* label) {
    test::require(tx != nullptr && tx->streaming_text().empty(), label);
    const auto& entries = tx->committed_entries();
    test::require(entries.size() == expected.size(), label);
    for (std::size_t i = 0; i < expected.size(); ++i) {
        test::require(entries[i].kind == expected[i].kind &&
                          entries[i].closed == expected[i].closed &&
                          entries[i].text == expected[i].text,
                      label);
    }
}

void run_two_windows_image_sync_test(const char* repo_root) {
    test::Scratch state("nexus-2w-img");
    test::write_roster_fixtures(
        state.path,
        R"({"version":2,"ais":[{"name":"alpha","accounts":["fixture"],"admin":true}]})");

    const auto png1 = make_synthetic_png(64u, 48u, 4096u);
    const auto png2 = make_synthetic_png(128u, 96u, 1024u);

    unsigned turn1_sends = 0;
    unsigned turn2_sends = 0;
    test::PerSessionMockHost host([&](const std::string& seat, std::string_view line) -> std::vector<std::string> {
        if (seat != "alpha") return {};
        if (line.find(kTurn1Prompt) != std::string_view::npos) {
            ++turn1_sends;
            return {
                R"({"type":"stream_event","parent_tool_use_id":null,"event":{"type":"message_start","message":{"id":"2wi-t1"}}})",
                test::make_text_delta(kTurn1Partial),
            };
        }
        if (line.find(kTurn2Prompt) != std::string_view::npos) {
            ++turn2_sends;
            return {
                R"({"type":"stream_event","parent_tool_use_id":null,"event":{"type":"message_start","message":{"id":"2wi-t2"}}})",
                test::make_text_delta(kTurn2Partial),
            };
        }
        return {};
    });

    bus::ManualClock clock(1'700'000'000'000ULL);
    engine::EngineConfig server_cfg;
    server_cfg.state_dir = state.path.string();
    server_cfg.game_dir = repo_root;
    server_cfg.day1_bridge_nova_clis = false;
    server_cfg.server_guid = "0193a6f2-4c1e-7d3b-9a52-61f0c8e2b839";
    server_cfg.clock_override = &clock;
    server_cfg.driver_process_host_override = &host;
    server_cfg.local_roster_window = true;

    std::uint64_t alpha_id = 0;
    std::vector<TranscriptSnapshot> settled_transcript;

    // Phases 1-3: Boot 2 simultaneous windows, Turn 1 + image 1 from Window A, Turn 2 + image 2 from Window B.
    {
        engine::UnifiedServerEngine server(server_cfg);
        test::require(server.open().ok(), "open UnifiedServerEngine");

        const auto persist_st = server.store().transact([&](store::Transaction& tx) {
            auto s1 = tx.put("kv", "alpha-img-1", png1);
            if (!s1.is_ok()) return s1;
            return tx.put("kv", "alpha-img-2", png2);
        });
        test::require(persist_st.is_ok(), "persist synthetic PNG blobs in server store");

        engine::EngineConfig cfg_a = server_cfg;
        cfg_a.sync_client_id = "window-a";
        cfg_a.roster_selection_path = (state.path / "selection-a.bin").string();

        engine::EngineConfig cfg_b = server_cfg;
        cfg_b.sync_client_id = "window-b";
        cfg_b.roster_selection_path = (state.path / "selection-b.bin").string();

        sync::MemoryChannelPair link_a;
        test::require(server.start_sync_channel(link_a.server_side(), make_server_options()).ok(),
                      "start Window A sync channel");
        WindowPeer win_a(cfg_a);
        win_a.open(link_a.window_side());

        sync::MemoryChannelPair link_b;
        sync::ServerSync sync_b(server.store(), link_b.server_side(), make_server_options());
        sync_b.set_active_connection(2);
        sync_b.set_command_handler(sync::make_submit_prompt_command_handler(
            [](const sync::SyncCommand&, const sync::SubmitPromptRequest& req, store::Transaction& tx) {
                if (!tx.get(drivers::DriverSessionManager::kSessionKind, req.session_id)) {
                    return sync::Status::make(sync::Code::NotFound, "unknown session");
                }
                return sync::Status::ok();
            }));
        test::require(sync_b.start().is_ok(), "start Window B ServerSync");
        WindowPeer win_b(cfg_b);
        win_b.open(link_b.window_side());

        auto pump_all = [&](unsigned rounds = 8) {
            for (unsigned r = 0; r < rounds; ++r) {
                server.pump_sync();
                test::require(sync_b.tick().is_ok(), "tick Window B ServerSync");
                win_a.render_frame();
                win_b.render_frame();
            }
        };
        auto pump_until = [&](auto&& pred, unsigned max_rounds = 48) {
            for (unsigned i = 0; i < max_rounds; ++i) {
                if (pred()) return true;
                pump_all(2);
            }
            return pred();
        };

        // Publish synthetic PNG blobs onto both sync channels.
        test::require(server.server_sync()->put_blob("blob-alpha-1", store::ByteSpan(png1)).is_ok() &&
                          server.server_sync()->put_blob("blob-alpha-2", store::ByteSpan(png2)).is_ok() &&
                          sync_b.put_blob("blob-alpha-1", store::ByteSpan(png1)).is_ok() &&
                          sync_b.put_blob("blob-alpha-2", store::ByteSpan(png2)).is_ok(),
                      "publish synthetic PNG blobs to both windows");

        // Phase 1: Initial clean state on both windows.
        pump_all();
        test::require(win_a.ready() && win_b.ready(), "both windows became ready");
        const auto alpha_a = win_a.tab("alpha");
        const auto alpha_b = win_b.tab("alpha");
        test::require(alpha_a.session_id != 0 && alpha_a.session_id == alpha_b.session_id,
                      "both windows bound to the same alpha session_id");
        alpha_id = alpha_a.session_id;
        const std::string alpha_sid = std::to_string(alpha_id);
        win_a.select(alpha_a, pump_all);
        win_b.select(alpha_b, pump_all);
        win_a.verify_render_clean();
        win_b.verify_render_clean();

        // Phase 2: Window A submits Turn 1 + image 1 -> BOTH windows observe stream, image 1, and identical settle.
        win_a.type_and_submit(alpha_a, kTurn1Prompt, pump_all);
        test::require(pump_until([&] {
                          const auto* ta = win_a.transcript(alpha_id);
                          const auto* tb = win_b.transcript(alpha_id);
                          return turn1_sends == 1u && ta && tb &&
                                 test::is_visible_stream_prefix(ta->streaming_text(), kTurn1Partial) &&
                                 test::is_visible_stream_prefix(tb->streaming_text(), kTurn1Partial);
                      }),
                      "BOTH windows observed Turn 1 streaming prefix");

        win_a.shell().image_cache().want("alpha:img1", "/tmp/plot1.png", "blob-alpha-1", "plot 1", 1u);
        win_b.shell().image_cache().want("alpha:img1", "/tmp/plot1.png", "blob-alpha-1", "plot 1", 1u);

        test::enqueue_completion(host, "alpha", kTurn1Suffix, kTurn1Full);
        test::require(pump_until([&] {
                          const auto* drv = server.drivers().session(alpha_sid);
                          const auto* ta = win_a.transcript(alpha_id);
                          const auto* tb = win_b.transcript(alpha_id);
                          return drv && drv->open_turn == 0 && drv->next_turn == 2 &&
                                 ta && ta->streaming_text().empty() && ta->committed_entries().size() == 2 &&
                                 tb && tb->streaming_text().empty() && tb->committed_entries().size() == 2 &&
                                 ta->committed_entries()[1].text == kTurn1Full &&
                                 tb->committed_entries()[1].text == kTurn1Full;
                      }),
                      "BOTH windows observed Turn 1 settled identically");
        pump_all(12);
        win_a.verify_shown_image("alpha:img1", "blob-alpha-1", 64u, 48u, png1,
                                 "Window A synced image 1 byte-for-byte");
        win_b.verify_shown_image("alpha:img1", "blob-alpha-1", 64u, 48u, png1,
                                 "Window B synced image 1 byte-for-byte");
        win_a.verify_render_clean();
        win_b.verify_render_clean();

        // Phase 3: Window B submits Turn 2 + image 2 -> BOTH windows observe stream, both images, and identical settle.
        win_b.type_and_submit(alpha_b, kTurn2Prompt, pump_all);
        test::require(pump_until([&] {
                          const auto* ta = win_a.transcript(alpha_id);
                          const auto* tb = win_b.transcript(alpha_id);
                          return turn2_sends == 1u && ta && tb &&
                                 test::is_visible_stream_prefix(ta->streaming_text(), kTurn2Partial) &&
                                 test::is_visible_stream_prefix(tb->streaming_text(), kTurn2Partial);
                      }),
                      "BOTH windows observed Turn 2 streaming prefix");

        win_a.shell().image_cache().want("alpha:img2", "/tmp/plot2.png", "blob-alpha-2", "plot 2", 2u);
        win_b.shell().image_cache().want("alpha:img2", "/tmp/plot2.png", "blob-alpha-2", "plot 2", 2u);

        test::enqueue_completion(host, "alpha", kTurn2Suffix, kTurn2Full);
        test::require(pump_until([&] {
                          const auto* drv = server.drivers().session(alpha_sid);
                          const auto* ta = win_a.transcript(alpha_id);
                          const auto* tb = win_b.transcript(alpha_id);
                          return drv && drv->open_turn == 0 && drv->next_turn == 3 &&
                                 ta && ta->streaming_text().empty() && ta->committed_entries().size() == 4 &&
                                 tb && tb->streaming_text().empty() && tb->committed_entries().size() == 4 &&
                                 ta->committed_entries()[3].text == kTurn2Full &&
                                 tb->committed_entries()[3].text == kTurn2Full;
                      }),
                      "BOTH windows observed Turn 2 settled identically");
        pump_all(12);
        win_a.verify_shown_image("alpha:img1", "blob-alpha-1", 64u, 48u, png1,
                                 "Window A kept image 1 intact after Turn 2");
        win_a.verify_shown_image("alpha:img2", "blob-alpha-2", 128u, 96u, png2,
                                 "Window A synced image 2 byte-for-byte");
        win_b.verify_shown_image("alpha:img1", "blob-alpha-1", 64u, 48u, png1,
                                 "Window B kept image 1 intact after Turn 2");
        win_b.verify_shown_image("alpha:img2", "blob-alpha-2", 128u, 96u, png2,
                                 "Window B synced image 2 byte-for-byte");

        settled_transcript = snapshot_transcript(win_a.transcript(alpha_id));
        verify_transcript_matches(win_b.transcript(alpha_id), settled_transcript,
                                  "Window B transcript matches Window A verbatim");
        test::require(turn1_sends == 1u && turn2_sends == 1u && host.spawned_specs().size() == 1u,
                      "exact single driver spawn and single send per turn");
        win_a.verify_render_clean();
        win_b.verify_render_clean();

        sync_b.stop();
        server.stop_sync_channel();
    }

    // Phase 4: Full server + both-window reopen preserves both turns and both image attachments verbatim
    // with zero driver spawns and zero replay.
    {
        const std::size_t spawns_before_reopen = host.spawned_specs().size();
        engine::UnifiedServerEngine server(server_cfg);
        test::require(server.open().ok(), "reopen UnifiedServerEngine");

        const auto saved1 = server.store().get("kv", "alpha-img-1");
        const auto saved2 = server.store().get("kv", "alpha-img-2");
        test::require(saved1.has_value() && saved1->value == png1 &&
                          saved2.has_value() && saved2->value == png2,
                      "persisted PNG blobs survived server reopen byte-for-byte");

        engine::EngineConfig cfg_a = server_cfg;
        cfg_a.sync_client_id = "window-a";
        cfg_a.roster_selection_path = (state.path / "selection-a.bin").string();

        engine::EngineConfig cfg_b = server_cfg;
        cfg_b.sync_client_id = "window-b";
        cfg_b.roster_selection_path = (state.path / "selection-b.bin").string();

        sync::MemoryChannelPair link_a;
        test::require(server.start_sync_channel(link_a.server_side(), make_server_options()).ok(),
                      "reopen Window A sync channel");
        WindowPeer win_a(cfg_a);
        win_a.open(link_a.window_side());

        sync::MemoryChannelPair link_b;
        sync::ServerSync sync_b(server.store(), link_b.server_side(), make_server_options());
        sync_b.set_active_connection(2);
        test::require(sync_b.start().is_ok(), "reopen Window B ServerSync");
        WindowPeer win_b(cfg_b);
        win_b.open(link_b.window_side());

        auto pump_all = [&](unsigned rounds = 8) {
            for (unsigned r = 0; r < rounds; ++r) {
                server.pump_sync();
                test::require(sync_b.tick().is_ok(), "tick reopened Window B ServerSync");
                win_a.render_frame();
                win_b.render_frame();
            }
        };

        test::require(server.server_sync()->put_blob("blob-alpha-1", store::ByteSpan(saved1->value)).is_ok() &&
                          server.server_sync()->put_blob("blob-alpha-2", store::ByteSpan(saved2->value)).is_ok() &&
                          sync_b.put_blob("blob-alpha-1", store::ByteSpan(saved1->value)).is_ok() &&
                          sync_b.put_blob("blob-alpha-2", store::ByteSpan(saved2->value)).is_ok(),
                      "re-publish persisted PNG blobs onto reopened windows");

        pump_all();
        test::require(win_a.ready() && win_b.ready(), "both reopened windows became ready");
        const auto alpha_a = win_a.tab("alpha");
        const auto alpha_b = win_b.tab("alpha");
        test::require(alpha_a.session_id == alpha_id && alpha_b.session_id == alpha_id,
                      "reopen preserved alpha session identity on both windows");
        win_a.select(alpha_a, pump_all);
        win_b.select(alpha_b, pump_all);

        win_a.shell().image_cache().want("alpha:img1", "/tmp/plot1.png", "blob-alpha-1", "plot 1", 1u);
        win_a.shell().image_cache().want("alpha:img2", "/tmp/plot2.png", "blob-alpha-2", "plot 2", 2u);
        win_b.shell().image_cache().want("alpha:img1", "/tmp/plot1.png", "blob-alpha-1", "plot 1", 1u);
        win_b.shell().image_cache().want("alpha:img2", "/tmp/plot2.png", "blob-alpha-2", "plot 2", 2u);
        pump_all(16);

        verify_transcript_matches(win_a.transcript(alpha_id), settled_transcript,
                                  "reopened Window A preserved both turns verbatim");
        verify_transcript_matches(win_b.transcript(alpha_id), settled_transcript,
                                  "reopened Window B preserved both turns verbatim");
        win_a.verify_shown_image("alpha:img1", "blob-alpha-1", 64u, 48u, png1,
                                 "reopened Window A restored image 1 byte-for-byte");
        win_a.verify_shown_image("alpha:img2", "blob-alpha-2", 128u, 96u, png2,
                                 "reopened Window A restored image 2 byte-for-byte");
        win_b.verify_shown_image("alpha:img1", "blob-alpha-1", 64u, 48u, png1,
                                 "reopened Window B restored image 1 byte-for-byte");
        win_b.verify_shown_image("alpha:img2", "blob-alpha-2", 128u, 96u, png2,
                                 "reopened Window B restored image 2 byte-for-byte");

        test::require(turn1_sends == 1u && turn2_sends == 1u &&
                          host.spawned_specs().size() == spawns_before_reopen,
                      "reopen had zero driver spawns and zero replay");
        win_a.verify_render_clean();
        win_b.verify_render_clean();

        sync_b.stop();
        server.stop_sync_channel();
    }

    std::cout << "desktop two-windows image sync: 4/4 phases passed\n";
}

}  // namespace

int main(int argc, char** argv) {
    try {
        if (argc < 2) {
            std::cerr << "expected the Nexus source root\n";
            return 2;
        }
        run_two_windows_image_sync_test(argv[1]);
        return 0;
    } catch (const std::exception& ex) {
        std::cerr << "FAIL: " << ex.what() << "\n";
        return 1;
    }
}

#include "app/engine/engine.h"
#include "app/engine/ui_layer_store.h"
#include "app/sync/wire.h"
#include "core/window/window.h"
#if defined(NEXUS_TEST_PRAX_WINDOW)
#include "app/window_prax/prax_painter.h"
#endif

#include <algorithm>
#include <array>
#include <chrono>
#include <cstdio>
#include <cstdint>
#include <memory>
#include <string>
#include <string_view>
#include <thread>
#include <utility>
#include <vector>

namespace {
namespace ci = nexus::core::interface;
namespace cp = nexus::core::platform;
namespace cw = nexus::core::window;
namespace ae = nexus::app::engine;
using namespace std::chrono_literals;

bool expect(bool condition, const char* description) {
    if (!condition) std::fprintf(stderr, "engine surface: %s\n", description);
    return condition;
}

#if !defined(NEXUS_TEST_PRAX_WINDOW)
bool stock_ai_composer(const ae::EngineConfig& config) {
    ae::UnifiedWindowEngine engine(config);
    if (!expect(engine.open().ok(), "open stock script tree")) return false;
    auto& shell = engine.shell();

    nexus::app::window::TabState board;
    board.tab_id = 1;
    board.group = nexus::app::window::TabGroup::Dashboard;
    board.title = "Dashboard";
    if (!expect(shell.open_tab(board).is_ok(), "open a dashboard's tab")) return false;
    nexus::app::window::TabState tab;
    tab.tab_id = 2;
    tab.session_id = 101;
    tab.title = "Fixture AI";
    if (!expect(shell.open_tab(tab).is_ok(), "open first AI tab")) return false;
    tab.tab_id = 3;
    tab.session_id = 202;
    tab.title = "Other Fixture";
    if (!expect(shell.open_tab(tab).is_ok(), "open second AI tab")) return false;

    std::vector<std::uint8_t> rgba;
    cw::TextCaret caret{};
    const auto render = [&](std::uint64_t frame) {
        return engine.render_surface_rgba("scripts/sprint/dashboard.star", "build_sprint_dashboard", "",
                                           frame, 640, 400, rgba, 1.0f, &caret, true).ok();
    };
    const auto type = [&](std::string_view text) {
        ci::Input input{};
        input.kind = ci::InputKind::text;
        input.text = text;
        engine.route_input(input);
    };

    if (!expect(render(1), "paint dashboard") ||
        !expect(shell.focused_composer_session() == 0 && caret.width == 0, "dashboard has no composer")) {
        return false;
    }
    type("dashboard input");
    if (!expect(shell.select_tab(2, 0.0).is_ok() && render(2), "paint selected stock AI view") ||
        !expect(shell.focused_composer_session() == 101 && (caret.width != 0),
                "stock AI composer accepts typing without a click")) return false;

    type("Café");
    ci::Input input{};
    input.kind = ci::InputKind::key_down;
    input.key_sym = 8;
    engine.route_input(input);
    type("e");
    if (!expect(render(3), "paint edited draft") ||
        !expect(shell.draft_for_session(101).text == "Cafe" && (caret.width != 0),
                "native text and editing keys reach the selected draft")) return false;

    if (!expect(shell.select_tab(3, 0.0).is_ok(), "select other AI") ||
        !expect(shell.focused_composer_session() == 0, "stale frame cannot edit the new selection") ||
        !expect(render(4) && shell.focused_composer_session() == 202, "focus the second AI draft")) return false;
    type("other");
    if (!expect(shell.draft_for_session(202).text == "other", "second AI has its own draft") ||
        !expect(shell.select_tab(1, 0.0).is_ok() && render(5) && caret.width == 0, "return to dashboard")) {
        return false;
    }
    type("dashboard input");
    return expect(shell.select_tab(2, 0.0).is_ok() && render(6) && (caret.width != 0) &&
                      shell.draft_for_session(101).text == "Cafe" && shell.draft_for_session(202).text == "other",
                  "returning to the first AI restores its own edited draft");
}

bool live_selected_tab_opacity(const ae::EngineConfig& config) {
    namespace layer = ae::ui_layer_store;
    namespace store = nexus::app::store;
    namespace sync = nexus::app::sync;
    store::MemFs fs;
    std::unique_ptr<store::Store> state;
    if (!expect(store::Store::open(fs, "ui-layer", store::OpenOptions{}, state).is_ok(),
                "open customization fixture store")) return false;

    sync::MemoryChannelPair link;
    sync::ServerSync server(*state, link.server_side());
    ae::UnifiedWindowEngine window(config);
    if (!expect(server.start().is_ok() && window.open(&link.window_side()).ok(),
                "open window with a live settings connection")) return false;
    nexus::app::window::TabState shown;   // a tab no server's list takes away
    shown.tab_id = 7;
    shown.group = nexus::app::window::TabGroup::Terminal;
    shown.title = "Terminal";
    if (!expect(window.shell().open_tab(shown).is_ok(), "open a tab to show")) return false;

    constexpr std::uint32_t width = 160;
    constexpr std::uint32_t height = 96;
    std::vector<std::uint8_t> rgba;
    std::uint64_t frame = 0;
    const auto paint = [&](std::array<std::uint8_t, 4> expected, const char* description) {
        if (!expect(server.tick().is_ok(), "sync customization state") ||
            !expect(window.render_surface_rgba("", "", "", ++frame, width, height, rgba).ok() &&
                    rgba.size() == width * height * 4u, "render desktop chrome")) return false;

        // Inside the selected pill, left of the label. Select a second pixel
        // outside the pill to make sure only the highlight is affected.
        constexpr std::size_t pill = (16 * width + 26) * 4u;
        constexpr std::size_t header = 16 * width * 4u;
        return expect(std::equal(expected.begin(), expected.end(), rgba.begin() + pill) &&
                      rgba[header] == 0 && rgba[header + 1] == 0 && rgba[header + 2] == 0 &&
                      rgba[header + 3] == 255, description);
    };
    const auto put_layer = [&](const std::string& settings) {
        store::AdditiveRecordBuilder record;
        record.add_str(settings);
        return expect(state->transact([&](store::Transaction& tx) {
            return tx.put(layer::kLayerKind, layer::kLayerKey, record.finish());
        }).is_ok(), "write customization fixture");
    };
    const auto erase_layer = [&]() {
        return expect(state->transact([](store::Transaction& tx) {
            return tx.erase(layer::kLayerKind, layer::kLayerKey);
        }).is_ok(), "remove customization fixture");
    };

    constexpr std::array<std::uint8_t, 4> stock{67, 98, 128, 255};
    constexpr std::array<std::uint8_t, 4> opaque{134, 197, 255, 255};
    constexpr std::array<std::uint8_t, 4> transparent{0, 0, 0, 255};
    return paint(stock, "use stock selected tab opacity") &&
           put_layer(R"({"version":1,"settings":{"tab_style":{"selected_opacity":1}}})") &&
           paint(opaque, "apply an opaque highlight on the next frame") &&
           put_layer(R"({"version":1,"settings":{"tab_style":{"selected_opacity":2}}})") &&
           paint(opaque, "keep the last good highlight when validation refuses a value") &&
           put_layer(R"({"version":1,"settings":{"tab_style":{"selected_opacity":0}}})") &&
           paint(transparent, "apply a transparent highlight without restarting the window") &&
           put_layer(R"({"version":1,"settings":{"tab_style":{}}})") &&
           paint(stock, "restore stock opacity when the setting is unset") &&
           put_layer(R"({"version":1,"settings":{"tab_style":{"selected_opacity":1}}})") &&
           paint(opaque, "apply a new highlight after resetting") &&
           erase_layer() && paint(stock, "restore stock opacity when the layer is removed");
}

#endif

bool receive(ci::Session& session, const cp::Handle& connection, ci::Message& message) {
    const auto deadline = std::chrono::steady_clock::now() + 5s;
    while (std::chrono::steady_clock::now() < deadline) {
        bool has_message = false;
        const auto status = session.poll_recv(connection, message, has_message);
        if (!expect(status.ok(), status.what.c_str())) return false;
        // The window's side of the exchange for secrets and sign-ins comes when it will (app/signin/private_link.h).
        if (has_message && message.kind == ci::MessageKind::channel && message.channel.name == "app.pair.sync.private") {
            continue;
        }
        if (has_message) return true;
        std::this_thread::sleep_for(1ms);
    }
    return expect(false, "timed out waiting for app");
}

bool present_tick(ci::Session& session, const cp::Handle& connection, cw::Presenter& presenter,
                  ae::UnifiedWindowEngine& reference, std::uint64_t sequence,
                  std::uint32_t width, std::uint32_t height, float scale) {
    const cw::WindowGeometry geometry{width, height, scale, {}, true};
    if (!expect(presenter.set_geometry(geometry).ok(), "set presenter geometry")) return false;
    ci::Message tick{};
    tick.kind = ci::MessageKind::frame_tick;
    tick.frame_tick = {sequence, width, height, width / scale, height / scale, scale};

    ci::Message message{};
    if (!expect(session.send(connection, tick).ok(), "send frame tick") ||
        !receive(session, connection, message) ||
        !expect(message.kind == ci::MessageKind::surface, "receive surface before heartbeat")) return false;

    const auto& frame = message.surface;
#if defined(__APPLE__)
    constexpr auto kind = ci::SurfaceKind::iosurface;
#else
    constexpr auto kind = ci::SurfaceKind::shm;
#endif
    if (!expect(frame.frame_number == sequence && frame.width_px == width && frame.height_px == height &&
                frame.scale == scale && frame.kind == kind && frame.stride >= width * 4u && frame.format == 2u,
                "check frame metadata")) return false;
    const cw::SurfaceDesc desc{frame.frame_number, frame.width_px, frame.height_px,
                               frame.scale, frame.kind, frame.stride, cw::PixelFormat::bgra8};
    const auto submitted = presenter.submit_surface(1, desc, nullptr, std::move(message.handle));
    ci::FrameTick presenter_tick{};
    if (!expect(submitted.ok(), submitted.what.c_str()) ||
        !expect(presenter.tick_frame(presenter_tick).ok(), "present imported surface")) return false;

    std::uint32_t actual_width = 0;
    std::uint32_t actual_height = 0;
    std::vector<std::uint8_t> actual;
    std::vector<std::uint8_t> expected;
    if (!expect(presenter.readback_presented(actual_width, actual_height, actual).ok(), "read presented pixels") ||
        !expect(reference.render_surface_rgba("scripts/sprint/dashboard.star", "build_sprint_dashboard",
                                              "", sequence, width, height, expected, scale, nullptr, true).ok(), "render reference") ||
        !expect(actual_width == width && actual_height == height && actual == expected,
                "match presented RGBA pixels to rendered frame")) return false;

    return receive(session, connection, message) &&
           expect(message.kind == ci::MessageKind::heartbeat && message.heartbeat.round == sequence,
                  "acknowledge frame tick");
}
#if !defined(NEXUS_TEST_PRAX_WINDOW)
// A tick that finds nothing changed is answered so, with no surface, and core goes on showing the last one.
bool unchanged_tick(ci::Session& session, const cp::Handle& connection, cw::Presenter& presenter, std::uint64_t sequence,
                    std::uint32_t width, std::uint32_t height, float scale) {
    std::uint32_t w = 0, h = 0;
    std::vector<std::uint8_t> before, after;
    ci::Message tick{}, message{};
    tick.kind = ci::MessageKind::frame_tick;
    tick.frame_tick = {sequence, width, height, width / scale, height / scale, scale};
    ci::FrameTick presenter_tick{};
    return expect(presenter.readback_presented(w, h, before).ok(), "read the shown frame") &&
           expect(session.send(connection, tick).ok(), "send a tick with nothing changed") &&
           receive(session, connection, message) &&
           expect(message.kind == ci::MessageKind::surface && message.surface.unchanged &&
                      message.surface.frame_number == sequence && !message.handle.valid(), "answered unchanged") &&
           receive(session, connection, message) &&
           expect(message.kind == ci::MessageKind::heartbeat && message.heartbeat.round == sequence, "and beaten") &&
           expect(presenter.tick_frame(presenter_tick).ok() && presenter.readback_presented(w, h, after).ok() &&
                      before == after, "the last frame stays up");
}
#endif

// Core could not take the last surface: the window is told so, and answers with a whole one though nothing changed.
bool must_draw_tick(ci::Session& session, const cp::Handle& connection, std::uint64_t sequence, std::uint32_t width,
                    std::uint32_t height, float scale) {
    ci::Message tick{}, message{};
    tick.kind = ci::MessageKind::frame_tick;
    tick.frame_tick = {sequence, width, height, width / scale, height / scale, scale};
    tick.frame_tick.must_draw = true;
    return expect(session.send(connection, tick).ok(), "send a tick that must be drawn") &&
           receive(session, connection, message) &&
           expect(message.kind == ci::MessageKind::surface && !message.surface.unchanged && message.handle.valid() &&
                      message.surface.frame_number == sequence, "answered with a surface") &&
           receive(session, connection, message) &&
           expect(message.kind == ci::MessageKind::heartbeat && message.heartbeat.round == sequence, "and beaten");
}

// Keeps the tree the game made and draws the hand-drawn picture.
class TreeKeeper final : public ae::WindowPainter {
public:
    explicit TreeKeeper(std::string& tree) : tree_(tree) {}
    bool show(const std::string&, const std::string& view, std::string&) override {
        tree_ = view;
        return true;
    }
    bool paint(const ae::WindowPaint& frame, Events&, std::string&) override {
        *frame.rgba = std::vector<std::uint8_t>(frame.legacy.rgba,
                                                frame.legacy.rgba + std::size_t{frame.width_px} * frame.height_px * 4u);
        return true;
    }
    bool input(const ci::Input&, double, Events&) override { return false; }
    bool focused_input(const ci::Input&, double, Events&) override { return false; }
    bool holds_press() const override { return false; }
    void cancel(double, bool, bool) override {}
    void forget() override {}
    ae::WindowOutput output() const override { return {}; }
    bool wants_frame(double) const override { return false; }

private:
    std::string& tree_;
};

// The camera housing over the window comes with core's frame tick and reaches the game: the header leaves it room, and
// has it back once the window is off it.
[[maybe_unused]] bool housing_tick(ae::EngineConfig config) {
    std::string tree;   // the window thread writes it before it answers a tick; read here after the answer
    config.window_painter = std::make_shared<TreeKeeper>(tree);
    cp::Handle core_end, app_end;
    if (!expect(cp::local_pair(core_end, app_end).ok(), "open the second IPC pair")) return false;
    NexusAppRunOptions options{};
    options.struct_size = sizeof(options);
    options.abi_version = NEXUS_APP_ABI_VERSION;
    options.connection_handle = app_end.get();
    std::thread app([&] {
        (void)ae::run_unified_l6_side(ci::Side::window, &options, config);
        app_end.reset();
    });
    ci::Session session(ci::Role::core);
    ci::Hello hello{};
    ci::Message message{};
    const auto tree_of = [&](std::uint64_t sequence, bool housing) {
        ci::Message tick{};
        tick.kind = ci::MessageKind::frame_tick;
        tick.frame_tick = {sequence, 640, 400, 640, 400, 1.0f};
        if (housing) {
            tick.frame_tick.notch_left = 220.0f;
            tick.frame_tick.notch_right = 420.0f;
            tick.frame_tick.notch_bottom = 32.0f;
        }
        if (!session.send(core_end, tick).ok()) return std::string();
        do {
            if (!receive(session, core_end, message)) return std::string();
        } while (message.kind != ci::MessageKind::heartbeat || message.heartbeat.round != sequence);
        return tree;
    };
    bool passed = expect(session.accept_hello(core_end, hello).ok(), "negotiate the second window") &&
                  receive(session, core_end, message) &&
                  expect(message.kind == ci::MessageKind::ready, "wait for the second window");
    if (passed) {
        const std::string plain = tree_of(1, false), housed = tree_of(2, true), again = tree_of(3, false);
        passed = expect(!plain.empty() && !housed.empty(), "the game's tree is painted") &&
                 expect(housed != plain, "a camera housing changes the header") &&
                 expect(again == plain, "and the header has its room back once there is none");
    }
    core_end.reset();
    app.join();
    if (!passed && options.error_buf[0] != '\0') std::fprintf(stderr, "%s\n", options.error_buf);
    return passed;
}

// A server of a wire this window cannot read: the window's process goes on, answers core, and draws the card that says
// which end to update (v1.0.80 View::refusal), as the reference, told the same, draws it.
bool refused_wire(ci::Session& session, const cp::Handle& connection, cw::Presenter& presenter,
                  ae::UnifiedWindowEngine& reference, nexus::app::sync::MemoryChannelPair& reference_link,
                  const ci::Channel& state_channel) {
    namespace sync = nexus::app::sync;
    sync::SyncVersion newer;
    newer.wire_major = newer.min_reader_major = 99;
    const auto alien = sync::wire::encode_frame(newer, sync::wire::MsgType::DeltaBatch, {});
    std::vector<std::uint8_t> before;
    if (!expect(reference.render_surface_rgba("scripts/sprint/dashboard.star", "build_sprint_dashboard", "", 7, 640, 400,
                                              before, 1.0f, nullptr, true).ok(), "the reference before")) return false;
    reference_link.inject_server_to_window(sync::kChannelState, nexus::app::store::ByteSpan(alien));
    ci::Message message{};
    message.kind = ci::MessageKind::channel;
    message.channel = {ci::ChannelOp::data, state_channel.id, state_channel.name, {}, alien};
    ci::Message beat{};
    beat.kind = ci::MessageKind::heartbeat;
    // Again and again, as a server that knows no better sends: none of it ends the window.
    for (std::uint64_t round = 100; round < 103; ++round) {
        beat.heartbeat.round = round;
        ci::Message answer{};
        if (!expect(session.send(connection, message).ok() && session.send(connection, beat).ok(), "send the refused wire") ||
            !receive(session, connection, answer) ||
            !expect(answer.kind == ci::MessageKind::heartbeat && answer.heartbeat.round == round,
                    "the window's process answers core after a refused wire")) return false;
    }
    // More than the window would ever hold unread (sync::kMaxFrameBytes and a chunk): a refused link is emptied.
    message.channel.payload.assign(512u * 1024u, 0);
    for (std::size_t sent = 0; sent <= sync::kMaxFrameBytes + 1024u * 1024u; sent += message.channel.payload.size()) {
        if (!expect(session.send(connection, message).ok(), "a refused link still takes what comes")) return false;
    }
    if (!present_tick(session, connection, presenter, reference, 8, 640, 400, 1.0f) ||
        !present_tick(session, connection, presenter, reference, 9, 640, 400, 2.0f) ||
        !expect(!reference.shell().link_refusal().empty(), "the refusal is known")) return false;
#if defined(NEXUS_TEST_PRAX_WINDOW)
    std::vector<std::uint8_t> after;
    if (!expect(reference.shell().disconnected_holds(), "its card is up") ||
        !expect(reference.render_surface_rgba("scripts/sprint/dashboard.star", "build_sprint_dashboard", "", 10, 640, 400,
                                              after, 1.0f, nullptr, true).ok() && after != before, "and drawn")) return false;
#endif
    return true;
}
}  // namespace

int main(int argc, char** argv) {
    if (argc != 2) return 2;
    ae::EngineConfig config;
    config.repo_root = argv[1];
    config.frame_time_override = [](std::uint64_t frame) {
        return ae::AnimationClock::Clock::time_point{} + 17ms * static_cast<std::int64_t>(frame);
    };
#if defined(NEXUS_TEST_PRAX_WINDOW)
    // The same process with the Prax window in it: each engine its own.
    auto reference_config = config;
    reference_config.window_painter = nexus::app::window_prax::make_prax_painter();
    if (!housing_tick(config)) return 1;
    config.window_painter = nexus::app::window_prax::make_prax_painter();
#else
    const auto& reference_config = config;
    if (!stock_ai_composer(config) || !live_selected_tab_opacity(config) || !housing_tick(config)) return 1;
#endif
    // Match the real window's connecting state without feeding it a server snapshot.
    nexus::app::sync::MemoryChannelPair reference_link;
    ae::UnifiedWindowEngine reference(reference_config);

    cw::Presenter presenter;
    cw::WindowOptions options{};
    options.headless = false;
    options.initial = {320, 200, 1.0f, {}, true};
    if (!expect(reference.open(&reference_link.window_side()).ok(), "open reference renderer") ||
        !expect(presenter.open(options).ok(), "open native surface presenter") ||
        !expect(presenter.activate_initial(1).ok(), "activate presenter stream")) return 1;

    cp::Handle core_end;
    cp::Handle app_end;
    if (!expect(cp::local_pair(core_end, app_end).ok(), "open local IPC pair")) return 1;
    NexusAppRunOptions app_options{};
    app_options.struct_size = sizeof(app_options);
    app_options.abi_version = NEXUS_APP_ABI_VERSION;
    app_options.connection_handle = app_end.get();
    std::thread app([&] {
        (void)ae::run_unified_l6_side(ci::Side::window, &app_options, config);
        app_end.reset();
    });

    ci::Session session(ci::Role::core);
    ci::Hello hello{};
    ci::Message ready{};
    ci::Channel state;
    const bool passed = expect(session.accept_hello(core_end, hello).ok(), "negotiate L6 interface") &&
        receive(session, core_end, ready) && expect(ready.kind == ci::MessageKind::ready, "wait for app readiness") &&
        receive(session, core_end, ready) &&
        expect(ready.kind == ci::MessageKind::channel && ready.channel.name == "app.pair.sync.state" &&
               !ready.channel.payload.empty(), "receive the window sync hello") &&
        (state = ready.channel, true) &&
        receive(session, core_end, ready) &&
        expect(ready.kind == ci::MessageKind::channel && ready.channel.name == "app.pair.sync.term" &&
               !ready.channel.payload.empty(), "and the hello of its end of the server's terminals") &&
        present_tick(session, core_end, presenter, reference, 1, 320, 200, 1.0f) &&
        present_tick(session, core_end, presenter, reference, 2, 640, 400, 2.0f) &&
        present_tick(session, core_end, presenter, reference, 3, 640, 400, 1.0f) &&
        present_tick(session, core_end, presenter, reference, 4, 481, 300, 2.0f) &&
#if !defined(NEXUS_TEST_PRAX_WINDOW)   // the drawn window is never still here: its selected tab breathes, as v1's
        unchanged_tick(session, core_end, presenter, 5, 481, 300, 2.0f) &&
#endif
        must_draw_tick(session, core_end, 6, 481, 300, 2.0f) &&
        present_tick(session, core_end, presenter, reference, 7, 640, 400, 2.0f) &&
        refused_wire(session, core_end, presenter, reference, reference_link, state);
    core_end.reset();
    app.join();
    if (!passed && app_options.error_buf[0] != '\0') std::fprintf(stderr, "%s\n", app_options.error_buf);
    return passed ? 0 : 1;
}

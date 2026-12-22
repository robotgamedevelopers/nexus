// Headless end-to-end integration test composing all 9 layers of nexus core through rescue::DisplayRuntime and the
// production `core run <root> <id>` executable:
//   L1 platform + L2 boot + L3 record + L4 crypto/link + L5 held + L6 interface + L7 supervisor + L8 window + L9 rescue.
#include <array>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <map>
#include <memory>
#include <string>
#include <thread>
#if !defined(_WIN32)
#include <unistd.h>
#endif
#include <vector>

#include "boot/boot.h"
#include "check.h"
#include "crypto/crypto.h"
#include "crypto/pq_sign.h"
#include "held/held.h"
#include "interface/interface.h"
#include "link/link.h"
#include "platform/platform.h"
#include "record/record.h"
#include "rescue/rescue.h"
#include "supervisor/supervisor.h"
#include "window/internal.h"
#include "window/window.h"

using namespace nexus::core;

namespace {

void phase(const char* name) {
    std::printf("-- %s\n", name);
    std::fflush(stdout);
}

class FakeClock final : public boot::Clock {
public:
    std::int64_t now = 100000;
    std::int64_t now_ms() override { return now; }
    void sleep_ms(int ms) override { now += ms; }
};

struct SigningKeys {
    std::array<std::uint8_t, crypto::kEd25519PublicKeyBytes> ed_pk{};
    std::array<std::uint8_t, crypto::kEd25519SecretKeyBytes> ed_sk{};
    crypto::Bytes pq_pk;
    crypto::Bytes pq_sk;

    void init() {
        std::array<std::uint8_t, 32> ed_seed{};
        std::array<std::uint8_t, 32> pq_seed{};
        for (std::size_t i = 0; i < 32; ++i) {
            ed_seed[i] = static_cast<std::uint8_t>(0x10u + i);
            pq_seed[i] = static_cast<std::uint8_t>(0x50u + i);
        }
        crypto::ed25519_keypair_from_seed(ed_seed, ed_pk, ed_sk);
        CHECK_OK(crypto::mldsa65_keypair_from_seed(pq_seed, pq_pk, pq_sk));
    }

    void write_trusted_keys(const std::string& root) const {
        const std::string line = "prod-root " + crypto::bytes_to_hex(ed_pk.data(), ed_pk.size()) + " " +
                                 crypto::bytes_to_hex(pq_pk.data(), pq_pk.size()) + "\n";
        CHECK_OK(platform::durable_replace(root + "/trusted_keys", line.data(), line.size()));
    }

    supervisor::AppPackage make_signed_package(const std::string& tag, std::uint64_t epoch) const {
        supervisor::AppPackage pkg;
        pkg.schema = {1, 0};
        pkg.min_readable_state_epoch = 0;
        pkg.current_state_epoch = epoch;
        pkg.server_bytes = "server-bin-" + tag;
        pkg.window_bytes = "window-bin-" + tag;
        const std::string hash = supervisor::hash_package(pkg);
        const auto srv_h = crypto::sha256(pkg.server_bytes);
        const auto win_h = crypto::sha256(pkg.window_bytes);
        const auto payload = crypto::build_app_signing_payload(hash, pkg.schema.major, pkg.schema.minor,
                                                               pkg.min_readable_state_epoch, pkg.current_state_epoch,
                                                               srv_h, win_h);
        CHECK_OK(crypto::sign_app_signature("prod-root", payload, ed_sk, pq_sk, pkg.signature));
        return pkg;
    }
};

class LiveHeldHost final : public supervisor::HeldHost {
public:
    explicit LiveHeldHost(held::Manager& mgr) : mgr_(mgr) {}
    std::vector<std::string> list_held() const override { return {}; }
    platform::Status lend_to(supervisor::PairId pair) override {
        lent_pair = pair;
        return {};
    }
    platform::Status activate(supervisor::PairId pair) override {
        active_pair = pair;
        return mgr_.begin_app(last_epoch);
    }
    void revoke(supervisor::PairId pair) override {
        if (lent_pair == pair) lent_pair = 0;
    }

    supervisor::PairId lent_pair = 0;
    supervisor::PairId active_pair = 0;
    held::Epoch last_epoch = 0;
private:
    held::Manager& mgr_;
};

// Headless AppPeer backed by real `platform::local_pair` + `interface::Session` channels per pair and RGBA surfaces.
class HeadlessAppPeer final : public supervisor::AppPeer {
public:
    struct PairChannel {
        std::string build_id;
        platform::Handle core_end;
        platform::Handle app_end;
        std::unique_ptr<interface::Session> core_sess;
        std::unique_ptr<interface::Session> app_sess;
        bool idle = false;
    };

    explicit HeadlessAppPeer(window::Presenter& presenter) : presenter_(presenter) {}

    platform::Status start_pair(supervisor::PairId pair, const std::string& build_id, const std::string&,
                                const std::vector<std::uint8_t>&) override {
        PairChannel ch;
        ch.build_id = build_id;
        platform::Status s = platform::local_pair(ch.core_end, ch.app_end);
        if (!s.ok()) return s;
        ch.core_sess = std::make_unique<interface::Session>(interface::Role::core);
        ch.app_sess = std::make_unique<interface::Session>(interface::Role::application);

        // Drive real L6 binary framing hello + hello_reply + ready over the local_pair!
        interface::Message hello{};
        hello.kind = interface::MessageKind::hello;
        hello.hello = {interface::Side::window, interface::kInterfaceMajor, 0, interface::kInterfaceMinor, interface::schema_build(), 0, 1};
        s = ch.app_sess->send(ch.app_end, hello);
        if (!s.ok()) return s;
        interface::Hello accepted{};
        s = ch.core_sess->accept_hello(ch.core_end, accepted);
        if (!s.ok()) return s;
        interface::Message got_reply{};
        s = ch.app_sess->recv(ch.app_end, got_reply);
        if (!s.ok()) return s;
        interface::Message ready_msg{};
        ready_msg.kind = interface::MessageKind::ready;
        ready_msg.ready = {interface::Side::window, build_id};
        s = ch.app_sess->send(ch.app_end, ready_msg);
        if (!s.ok()) return s;
        interface::Message got_ready{};
        s = ch.core_sess->recv(ch.core_end, got_ready);
        if (!s.ok()) return s;

        pairs_[pair] = std::move(ch);
        if (auto_boot_pairs) emit_healthy_boot(pair, build_rgba(build_id));
        return {};
    }

    platform::Status stop_pair(supervisor::PairId pair) override {
        pairs_.erase(pair);
        return {};
    }

    platform::Status request_handover(supervisor::PairId, std::vector<std::uint8_t>& out) override {
        out = {'h', 'o', '1'};
        return {};
    }

    void send_frame_tick(supervisor::PairId pair, std::uint64_t frame_seq) override {
        auto it = pairs_.find(pair);
        if (it == pairs_.end()) return;
        interface::Message tick{};
        tick.kind = interface::MessageKind::frame_tick;
        tick.frame_tick.frame_number = frame_seq;
        tick.frame_tick.width_px = 320;
        tick.frame_tick.height_px = 200;
        tick.frame_tick.width_logical = 320.0f;
        tick.frame_tick.height_logical = 200.0f;
        tick.frame_tick.scale = 1.0f;
        (void)it->second.core_sess->send(it->second.core_end, tick);
        interface::Message sink{};
        bool ready = false;
        (void)it->second.app_sess->poll_recv(it->second.app_end, sink, ready);
    }

    void switch_presentation(supervisor::PairId active_pair, std::uint64_t, std::uint64_t) override {
        switched_pair = active_pair;
    }

    void set_idle(supervisor::PairId pair, bool idle) override {
        if (auto it = pairs_.find(pair); it != pairs_.end()) it->second.idle = idle;
    }

    void poll_events(std::vector<supervisor::AppEvent>& out) override {
        out.swap(queued_);
        queued_.clear();
    }

    void emit_healthy_boot(supervisor::PairId pair, std::array<std::uint8_t, 4> rgba_color) {
        const std::uint32_t w = 320, h = 200;
        std::vector<std::uint8_t> px(w * h * 4u);
        for (std::size_t i = 0; i < px.size(); i += 4u) {
            px[i + 0] = rgba_color[0]; px[i + 1] = rgba_color[1];
            px[i + 2] = rgba_color[2]; px[i + 3] = rgba_color[3];
        }
        window::SurfaceDesc desc{1, w, h, 1.0f, interface::SurfaceKind::shm, w * 4u, window::PixelFormat::rgba8};
        CHECK_OK(presenter_.submit_surface(pair, desc, px.data()));

        auto push = [&](supervisor::AppRole role, supervisor::AppEvent::Kind kind) {
            supervisor::AppEvent ev{};
            ev.pair = pair;
            ev.role = role;
            ev.kind = kind;
            ev.version = {1, 0};
            ev.surface_handle = pair * 100 + 1;
            ev.frame_number = 1;
            queued_.push_back(std::move(ev));
        };
        push(supervisor::AppRole::server, supervisor::AppEvent::Kind::hello);
        push(supervisor::AppRole::window, supervisor::AppEvent::Kind::hello);
        push(supervisor::AppRole::server, supervisor::AppEvent::Kind::self_check_passed);
        push(supervisor::AppRole::server, supervisor::AppEvent::Kind::ready);
        push(supervisor::AppRole::window, supervisor::AppEvent::Kind::ready);
        push(supervisor::AppRole::window, supervisor::AppEvent::Kind::surface_frame);
    }

    void emit_heartbeat(supervisor::PairId pair) {
        for (auto role : {supervisor::AppRole::server, supervisor::AppRole::window}) {
            supervisor::AppEvent ev{};
            ev.pair = pair;
            ev.role = role;
            ev.kind = supervisor::AppEvent::Kind::heartbeat;
            queued_.push_back(std::move(ev));
        }
    }

    void inject_crash(supervisor::PairId pair, int exit_code = 13) {
        if (pairs_.count(pair) == 0) return;
        supervisor::AppEvent ev{};
        ev.pair = pair;
        ev.role = supervisor::AppRole::window;
        ev.kind = supervisor::AppEvent::Kind::exited;
        ev.exit_status = {false, exit_code};
        ev.detail = "simulated engine crash";
        queued_.push_back(std::move(ev));
    }

    platform::Status forward_input_to_app(supervisor::PairId pair, const interface::Message& msg, interface::Message& app_got) {
        auto it = pairs_.find(pair);
        if (it == pairs_.end()) return {platform::Code::not_found, 0, "pair missing"};
        if (auto s = it->second.core_sess->send(it->second.core_end, msg); !s.ok()) return s;
        return it->second.app_sess->recv(it->second.app_end, app_got);
    }

    std::array<std::uint8_t, 4> build_rgba(const std::string& build_id) const {
        auto it = build_colors.find(build_id);
        return it != build_colors.end() ? it->second : std::array<std::uint8_t, 4>{0x80u, 0x80u, 0x80u, 0xFFu};
    }

    bool auto_boot_pairs = true;
    supervisor::PairId switched_pair = 0;
    std::map<std::string, std::array<std::uint8_t, 4>> build_colors;

private:
    window::Presenter& presenter_;
    std::map<supervisor::PairId, PairChannel> pairs_;
    std::vector<supervisor::AppEvent> queued_;
};

bool region_has_rgb(const std::vector<std::uint8_t>& rgba, std::uint32_t w,
                    std::uint32_t y0, std::uint32_t y1, std::uint32_t rgb) {
    const std::uint8_t r = static_cast<std::uint8_t>(rgb >> 16u);
    const std::uint8_t g = static_cast<std::uint8_t>(rgb >> 8u);
    const std::uint8_t b = static_cast<std::uint8_t>(rgb);
    for (std::uint32_t y = y0; y < y1; ++y) {
        const std::size_t row = static_cast<std::size_t>(y) * w * 4u;
        for (std::uint32_t x = 0; x < w; ++x) {
            const std::size_t i = row + static_cast<std::size_t>(x) * 4u;
            if (rgba[i] == r && rgba[i + 1] == g && rgba[i + 2] == b && rgba[i + 3] == 0xFFu) return true;
        }
    }
    return false;
}

std::string grid_row_text(const rescue::Grid& grid, std::uint16_t row) {
    std::string s;
    for (std::uint16_t c = 0; c < grid.cols(); ++c) {
        const std::uint32_t cp = grid.cell(c, row).cp;
        s.push_back((cp >= 0x20u && cp < 0x7Fu) ? static_cast<char>(cp) : ' ');
    }
    return s;
}

void run_headless_all_layers_pipeline() {
    phase("1. boot + crypto + record + link + held + interface + supervisor + presenter normal stream");
    const std::string root = "all_layers_root";
    (void)platform::remove_tree(root);
    CHECK_OK(platform::durable_make_directory(root));

    SigningKeys keys;
    keys.init();
    keys.write_trusted_keys(root);

    // Layer 4 link UDP + AES-256-OCB loopback check.
    {
        auto check_link = [](const link::Status& ls, const char* expr, int ln) {
            check::report(ls.ok(), expr, __FILE__, ln, ls.what);
        };
        link::UdpSocket srv, cli;
        check_link(srv.open_bound("127.0.0.1", 0), "srv.open_bound", __LINE__);
        check_link(cli.open_client(false), "cli.open_client", __LINE__);
        link::Aes256OcbCipher tx, rx;
        std::vector<std::uint8_t> key(link::kAes256KeyBytes, 0x3Cu), wire_pkt, recv_pkt, opened;
        check_link(link::Aes256OcbCipher::create(key, tx), "tx.create", __LINE__);
        check_link(link::Aes256OcbCipher::create(key, rx), "rx.create", __LINE__);
        const std::uint8_t plain[] = "link-all-layers-ok";
        check_link(tx.seal(7, plain, sizeof(plain) - 1, wire_pkt), "tx.seal", __LINE__);
        check_link(cli.send({"127.0.0.1", srv.local_port()}, wire_pkt.data(), wire_pkt.size()), "cli.send", __LINE__);
        bool got = false;
        link::Endpoint from{};
        for (int tries = 0; tries < 50 && !got; ++tries) {
            check_link(srv.receive(from, recv_pkt, got), "srv.receive", __LINE__);
            if (!got) std::this_thread::sleep_for(std::chrono::milliseconds(2));
        }
        CHECK(got);
        std::uint64_t seq = 0;
        check_link(rx.open(recv_pkt.data(), recv_pkt.size(), seq, opened), "rx.open", __LINE__);
        CHECK(seq == 7 && opened.size() == sizeof(plain) - 1 && std::memcmp(opened.data(), plain, opened.size()) == 0);
    }

    supervisor::FileRecordStore store(root);
    CHECK_OK(store.init_survival());
    held::Manager held_mgr;
    CHECK_OK(held_mgr.open());
    LiveHeldHost held_host(held_mgr);

    rescue::DisplayRuntime runtime;
    window::WindowOptions wopts{};
    wopts.headless = true;
    wopts.initial = {320, 200, 1.0f, {}, true};
    wopts.rescue_width_px = 640;
    wopts.rescue_height_px = 400;
    CHECK_OK(runtime.open(wopts, 2, window::make_headless_backend_host()));

    HeadlessAppPeer peer(runtime.presenter());
    FakeClock clock;
    supervisor::Options sopts{};
    sopts.headless = true;
    sopts.crash_loop_limit = 2;
    sopts.probation_ms = 5000;
    supervisor::Supervisor sup(root, store, held_host, peer, clock, sopts);

    const auto pkg_v1 = keys.make_signed_package("v1", 1);
    std::string v1_id;
    CHECK_OK(sup.place(pkg_v1, v1_id));
    const std::array<std::uint8_t, 4> kEmerald = {0x10u, 0xCCu, 0x40u, 0xFFu};
    const std::array<std::uint8_t, 4> kSapphire = {0x20u, 0x60u, 0xEEu, 0xFFu};
    peer.build_colors[v1_id] = kEmerald;

    // Seed v1 as initial build via swap from initial rescue state and promote past probation.
    CHECK_OK(sup.start());
    CHECK(sup.snapshot().phase == supervisor::Phase::rescue);
    CHECK_OK(sup.swap(v1_id));
    interface::FrameTick tick{};
    CHECK_OK(runtime.step_frame(sup, tick));
    CHECK(sup.snapshot().phase == supervisor::Phase::probation);
    const supervisor::PairId v1_pair = sup.snapshot().active_pair;
    CHECK(v1_pair != 0);
    for (int step = 0; step < 6; ++step) {
        clock.now += 1000;
        peer.emit_heartbeat(v1_pair);
        CHECK_OK(runtime.step_frame(sup, tick));
    }
    CHECK(sup.snapshot().phase == supervisor::Phase::running);
    CHECK(sup.snapshot().last_good == v1_id);
    CHECK(held_host.active_pair == v1_pair && held_host.last_epoch >= 1);

    // Exit initial no-good-build rescue onto healthy v1 and verify presented emerald pixels + app input routing.
    CHECK(runtime.rescue().good_build_ready());
    CHECK_OK(runtime.recover_to_app(v1_pair));
    CHECK_OK(runtime.step_frame(sup, tick));
    CHECK(!runtime.rescue().active());
    CHECK(!runtime.presenter().snapshot().rescue_active);
    CHECK(runtime.presenter().snapshot().presented_owner == v1_pair);

    std::uint32_t pw = 0, ph = 0;
    std::vector<std::uint8_t> presented;
    CHECK_OK(runtime.presenter().readback_presented(pw, ph, presented));
    CHECK(pw == 320 && ph == 200);
    CHECK(region_has_rgb(presented, pw, 0, ph, 0x10CC40u));

    window::WindowEvent app_key{};
    app_key.kind = interface::InputKind::text;
    app_key.text[0] = 'h'; app_key.text[1] = 'i'; app_key.text_len = 2;
    CHECK_OK(runtime.presenter().inject_event(app_key));
    bool had_ev = false;
    interface::Message routed_msg{}, app_received{};
    window::OwnerId target = 0;
    std::vector<std::uint8_t> pty_bytes;
    CHECK_OK(runtime.route_next_input(had_ev, routed_msg, target, pty_bytes));
    CHECK(had_ev && target == v1_pair && pty_bytes.empty());
    CHECK_OK(peer.forward_input_to_app(v1_pair, routed_msg, app_received));
    CHECK(app_received.kind == interface::MessageKind::input && app_received.input.text == "hi");

    phase("2. supervisor crash-loop transition -> rescue banner + VT rendering + pixel readback");
    // Crash v1 twice within crash_loop_window_ms (with restart failing/crashing) to drive Supervisor into Phase::rescue.
    peer.auto_boot_pairs = false;
    peer.inject_crash(v1_pair, 139);
    clock.now += 10;
    CHECK_OK(runtime.step_frame(sup, tick));
    if (sup.snapshot().phase == supervisor::Phase::restarting_last_good) {
        peer.inject_crash(sup.snapshot().last_good_pair, 139);
        clock.now += 10;
        CHECK_OK(runtime.step_frame(sup, tick));
    }
    CHECK(sup.snapshot().phase == supervisor::Phase::rescue);
    CHECK(sup.is_shunned(v1_id));
    CHECK(runtime.rescue().active());
    CHECK(runtime.rescue().trigger() == rescue::Trigger::no_good_build);
    CHECK(runtime.rescue().banner().no_good_build);
    CHECK(runtime.rescue().banner().shun_count == 1);
    CHECK(runtime.rescue().banner().crash_count == 2 && std::string(runtime.rescue().banner().reason).find("exited") != std::string::npos);
    CHECK(!runtime.rescue().good_build_ready());
    CHECK(runtime.presenter().snapshot().rescue_active);
    CHECK(runtime.presenter().snapshot().presented_owner == window::kRescueOwner);

    // Run real CLI `core status <root>` and feed its diagnostic lines + ANSI color into the rescue VT grid.
    const std::string status_file = root + "/status_diag.txt";
    std::FILE* status_tmp = std::fopen(status_file.c_str(), "wb+");
    CHECK(status_tmp != nullptr);
    CHECK(supervisor::recovery_verb({"status", root}, status_tmp, stderr) == 0);
    std::rewind(status_tmp);
    std::string status_out = "\x1b[32mDIAG-OK\x1b[0m\r\n";
    char sbuf[256];
    while (std::size_t n = std::fread(sbuf, 1, sizeof(sbuf), status_tmp)) {
        for (std::size_t i = 0; i < n; ++i) {
            if (sbuf[i] == '\n') status_out.push_back('\r');
            status_out.push_back(sbuf[i]);
        }
    }
    std::fclose(status_tmp);
    CHECK_OK(platform::remove_file(status_file));
    runtime.feed_pty(reinterpret_cast<const std::uint8_t*>(status_out.data()), status_out.size());
    CHECK_OK(runtime.step_frame(sup, tick));

    CHECK(grid_row_text(runtime.rescue().grid(), 0).find("DIAG-OK") != std::string::npos);
    bool saw_phase_rescue = false;
    for (std::uint16_t r = 0; r < runtime.rescue().grid().rows(); ++r) {
        if (grid_row_text(runtime.rescue().grid(), r).find("app.phase=rescue") != std::string::npos) saw_phase_rescue = true;
    }
    CHECK(saw_phase_rescue);

    CHECK_OK(runtime.presenter().readback_presented(pw, ph, presented));
    CHECK(pw == 640 && ph == 400);
    // Row 0 banner (y in [0, 16)): crimson background 0x6E1B24 + bright foreground glyphs 0xFFF5F5.
    CHECK(region_has_rgb(presented, pw, 0, 16, 0x6E1B24u));
    CHECK(region_has_rgb(presented, pw, 0, 16, 0xFFF5F5u));
    // Row 1 banner (y in [16, 32)): dark crimson background 0x3D151A + amber foreground glyphs 0xFFE3B8.
    CHECK(region_has_rgb(presented, pw, 16, 32, 0x3D151Au));
    CHECK(region_has_rgb(presented, pw, 16, 32, 0xFFE3B8u));
    // Terminal PTY body (y in [32, 400)): dark background 0x0D1117 + ANSI green 0x57AB5A + default fg 0xE6EDF3.
    CHECK(region_has_rgb(presented, pw, 32, 400, 0x0D1117u));
    CHECK(region_has_rgb(presented, pw, 32, 80, 0x57AB5Au));
    CHECK(region_has_rgb(presented, pw, 32, 400, 0xE6EDF3u));

    phase("3. rescue input routing + chord refusal while broken + recovery back to v2 stream");
    // Premature rescue chord while no healthy build is running MUST refuse to exit rescue.
    window::WindowEvent chord_down{};
    chord_down.kind = interface::InputKind::key_down;
    chord_down.modifiers = interface::mod::alt | interface::mod::control | interface::mod::shift;
    chord_down.key_sym = 'r';
    chord_down.key_code = window::mac_keycode_for_ascii('r');
    CHECK_OK(runtime.presenter().inject_event(chord_down));
    window::WindowEvent chord_up = chord_down;
    chord_up.kind = interface::InputKind::key_up;
    CHECK_OK(runtime.presenter().inject_event(chord_up));

    window::WindowEvent cmd_text{};
    cmd_text.kind = interface::InputKind::text;
    std::memcpy(cmd_text.text, "status", 6);
    cmd_text.text_len = 6;
    CHECK_OK(runtime.presenter().inject_event(cmd_text));

    window::WindowEvent enter_ev{};
    enter_ev.kind = interface::InputKind::key_down;
    enter_ev.key_sym = 13;
    CHECK_OK(runtime.presenter().inject_event(enter_ev));

    window::WindowEvent up_ev{};
    up_ev.kind = interface::InputKind::key_down;
    up_ev.key_sym = 0xFF52u;
    CHECK_OK(runtime.presenter().inject_event(up_ev));

    // Chord events are intercepted and suppressed; first pop yields "status" routed to kRescueOwner!
    CHECK_OK(runtime.route_next_input(had_ev, routed_msg, target, pty_bytes));
    CHECK(runtime.rescue().active() && runtime.presenter().snapshot().rescue_active);
    CHECK(had_ev && target == window::kRescueOwner);
    CHECK(std::string(pty_bytes.begin(), pty_bytes.end()) == "status");

    CHECK_OK(runtime.route_next_input(had_ev, routed_msg, target, pty_bytes));
    CHECK(had_ev && target == window::kRescueOwner && pty_bytes.size() == 1 && pty_bytes[0] == '\r');

    CHECK_OK(runtime.route_next_input(had_ev, routed_msg, target, pty_bytes));
    CHECK(had_ev && target == window::kRescueOwner && std::string(pty_bytes.begin(), pty_bytes.end()) == "\x1b[A");

    // Deploy healthy signed v2 build, promote to running, and toggle out of rescue via platform chord!
    peer.auto_boot_pairs = true;
    const auto pkg_v2 = keys.make_signed_package("v2", 2);
    std::string v2_id;
    CHECK_OK(sup.place(pkg_v2, v2_id));
    peer.build_colors[v2_id] = kSapphire;
    CHECK_OK(sup.swap(v2_id));
    clock.now += 20;
    CHECK_OK(runtime.step_frame(sup, tick));
    const supervisor::PairId v2_pair = sup.snapshot().active_pair;
    CHECK(v2_pair != 0 && v2_pair != v1_pair);
    for (int step = 0; step < 6; ++step) {
        clock.now += 1000;
        peer.emit_heartbeat(v2_pair);
        CHECK_OK(runtime.step_frame(sup, tick));
    }
    CHECK(sup.snapshot().phase == supervisor::Phase::running && sup.snapshot().last_good == v2_id);
    CHECK(runtime.rescue().good_build_ready());

    // Now the platform rescue chord cleanly exits rescue onto v2's sapphire surface!
    CHECK_OK(runtime.presenter().inject_event(chord_down));
    CHECK_OK(runtime.presenter().inject_event(chord_up));
    CHECK_OK(runtime.route_next_input(had_ev, routed_msg, target, pty_bytes));
    CHECK(had_ev);
    CHECK_OK(runtime.step_frame(sup, tick));
    CHECK(!runtime.rescue().active());
    CHECK(!runtime.presenter().snapshot().rescue_active);
    CHECK(runtime.presenter().snapshot().presented_owner == v2_pair);

    CHECK_OK(runtime.presenter().readback_presented(pw, ph, presented));
    CHECK(pw == 320 && ph == 200);
    CHECK(region_has_rgb(presented, pw, 0, ph, 0x2060EEu));

    runtime.close();
    CHECK_OK(held_mgr.shutdown());
    CHECK_OK(platform::remove_tree(root));
}

void run_production_core_executable_boot() {
    phase("4. production nexus_core (`core run <root> <id>`) boot & lifeline integration");
#if defined(_WIN32)
    const std::string root = (std::filesystem::current_path() / "core_bin_root").string();
#else
    // Keep the Unix control socket path well under macOS's 103-byte sun_path limit even under deep cwd/TMPDIR.
    const std::string root = "/tmp/nx-al-" + std::to_string(static_cast<unsigned long>(::getpid()));
#endif
    (void)platform::remove_tree(root);
    CHECK_OK(platform::durable_make_directory(root));

    std::string placed_id;
    CHECK_OK(boot::install(root, NEXUS_CORE_BIN, placed_id));
    CHECK(!placed_id.empty());

#if defined(_WIN32)
    const std::string placed_exe = root + "/cores/" + placed_id + "/core.exe";
#else
    const std::string placed_exe = root + "/cores/" + placed_id + "/core";
#endif
    platform::Handle life_parent, life_child;
    CHECK_OK(platform::local_pair(life_parent, life_child));

    platform::SpawnOptions sp{};
    sp.argv = {placed_exe, "run", root, placed_id, "--headless"};
    sp.handles = {{0, life_child.get()}};
    for (int fd : {1, 2}) {
        platform::native_handle h = platform::standard_handle(fd);
        if (h != platform::invalid_handle) sp.handles.push_back({fd, h});
    }
    platform::Process proc;
    CHECK_OK(platform::Process::spawn(sp, proc));
    life_child.reset();

    // Wait for `core run` to boot all 9 layers and write `cores/<id>/good`, or to end, then close the lifeline for a
    // clean exit. Before the mark, `core run` execs a freshly placed binary, makes the root's survival storage (two
    // 3 MiB record slots and a 64 MiB ballast, each written and F_FULLFSYNCed: record.cpp init_survival_storage),
    // opens its control channel, and then runs its loop for DaemonOptions::mark_after_ms (1 s) before it marks. The
    // wait is bounded by the launcher's own deadline for the same mark (boot::LaunchOptions::deadline_ms, 60 s): the
    // core promises nothing sooner. The old 5 s bound failed on macOS CI under parallel disk-heavy tests, with the
    // daemon healthy and late (once with its control socket not yet made at 5 s).
    const std::string good_path = root + "/cores/" + placed_id + "/good";
    const auto spawned = std::chrono::steady_clock::now();
    const auto deadline = spawned + std::chrono::milliseconds(boot::LaunchOptions{}.deadline_ms);
    std::string good_text;
    platform::Status good_read;
    bool core_ended = false;
    platform::ExitStatus ended_status{};
    for (;;) {
        good_read = platform::read_file(good_path, 32, good_text);
        if (good_read.ok()) break;
        if (!proc.poll(core_ended, ended_status).ok() || core_ended) break;
        if (std::chrono::steady_clock::now() >= deadline) break;
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
    }
    const long long waited_ms = static_cast<long long>(
        std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - spawned).count());
    {
        // On failure: what was read, how long it waited, and how far the daemon got (its control socket is made
        // after the survival storage and before the loop that marks).
#if defined(_WIN32)
        const std::string control = "n/a (a named pipe)";
#else
        std::error_code ec;
        const std::string control = std::filesystem::exists(supervisor::control_endpoint(root), ec) ? "present" : "absent";
#endif
        std::uint64_t ballast = 0;
        const bool has_ballast = platform::file_size(root + "/ballast", ballast).ok();
        std::string got = good_read.ok() ? std::string("read \"") : "no mark (" + good_read.what + ")";
        if (good_read.ok()) {
            for (char c : good_text) got += (c == '\n') ? std::string("\\n") : std::string(1, c);
            got += "\"";
        }
        check::report(good_text == "good\n", "good_text == \"good\\n\"", __FILE__, __LINE__,
                      got + " after " + std::to_string(waited_ms) + " ms; core run " +
                          (core_ended ? "had ended (" + std::string(ended_status.signaled ? "signal " : "exit code ") +
                                            std::to_string(ended_status.code) + ")"
                                      : "still running") +
                          "; control socket " + control + "; ballast " +
                          (has_ballast ? std::to_string(ballast) + " bytes" : "absent"));
    }
    if (good_text == "good\n") std::printf("core run marked its build good %lld ms after it was spawned\n", waited_ms);
    if (core_ended) {
        (void)platform::remove_tree(root);
        return;
    }
    std::string ctrl_reply;
    CHECK_OK(supervisor::control_request(root, "status", ctrl_reply));
    CHECK(ctrl_reply.rfind("ok phase=", 0) == 0);
    life_parent.reset();

    platform::ExitStatus es{};
    CHECK_OK(proc.wait(es));
    CHECK(!es.signaled && es.code == 0);
    CHECK_OK(platform::remove_tree(root));
}

}  // namespace

int main() {
    run_headless_all_layers_pipeline();
    run_production_core_executable_boot();
    return check::finish("core_all_layers_integration_test");
}

// End-to-end Core L1-L7 kernel acceptance test (docs/design/nexus-2.md, "The acceptance test for core"):
// Wires Supervisor (L7) through adapters to real CoreRecord (L3), real held::Manager OS worker (L5),
// real Core.schema binary interface::Session over platform::local_pair() (L6), and real loopback UDP
// PQ 256-bit AES-256-OCB3 link::Session with roaming named channels (L4) over L1/L2 primitives.
// Proves all 7 broken swaps roll back cleanly to last_good with zero link/held drops, followed by valid v2 promotion.
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <map>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

#include "check.h"
#include "held/held.h"
#include "interface/interface.h"
#include "link/link.h"
#include "platform/platform.h"
#include "record/record.h"
#include "supervisor/adapters.h"
#include "supervisor/supervisor.h"

using namespace nexus::core;
namespace fs = std::filesystem;
using platform::Code;

namespace {

std::string g_self_path;

int run_held_worker(int argc, char** argv) {
    if (argc < 2 || std::strcmp(argv[1], "held-worker") != 0) return -1;
    std::setvbuf(stdin, nullptr, _IONBF, 0);
    std::setvbuf(stdout, nullptr, _IONBF, 0);
    std::string token;
    platform::environment_value(held::held_env_name, token);
    char buf[256];
    while (std::fgets(buf, sizeof buf, stdin) != nullptr) {
        if (std::strcmp(buf, "quit\n") == 0 || std::strcmp(buf, "quit\r\n") == 0) break;
        if (std::strcmp(buf, "ping\n") == 0 || std::strcmp(buf, "ping\r\n") == 0) {
            std::string reply = "pong:" + token + "\n";
            std::fwrite(reply.data(), 1, reply.size(), stdout);
            std::fflush(stdout);
        }
    }
    return 0;
}

class AccClock final : public boot::Clock, public link::Clock {
public:
    std::int64_t now = 100000;
    std::int64_t now_ms() override { return now; }
    void sleep_ms(int ms) override { now += ms; }
};

enum class AppMode {
    healthy,
    crash_start,
    hang_start,
    fail_check,
    wrong_iface_ver,
    crash_probation,
    hang_probation,
    no_surface,
};

struct AppBehavior {
    AppMode mode = AppMode::healthy;
    std::uint32_t iface_major = 1;
    std::uint32_t iface_minor = 0;
    std::uint64_t surface_handle = 100;
    std::string handover_tag = "ho-v1";
};

struct EndpointBox {
    std::mutex mu;
    platform::Handle srv_conn;
    platform::Handle win_conn;
    interface::Session srv_session{interface::Role::application};
    interface::Session win_session{interface::Role::application};
    AppBehavior behavior;
    std::vector<std::uint8_t> received_handover;
    std::vector<std::string> channel_msgs;
    std::uint64_t hb_round = 1;
    bool handshake_ok = false;
    bool stopped = false;
};

class KernelHarness {
public:
    explicit KernelHarness(supervisor::InterfaceAppPeer*& peer_ref) : peer_ref_(peer_ref) {}
    std::map<std::string, AppBehavior> behaviors;

    platform::Status launch(supervisor::PairId pair, const std::string& build_id, const std::string&,
                            const std::vector<std::uint8_t>& handover, platform::Handle srv_app,
                            platform::Handle win_app) {
        auto box = std::make_shared<EndpointBox>();
        box->srv_conn = std::move(srv_app);
        box->win_conn = std::move(win_app);
        box->received_handover = handover;
        auto it = behaviors.find(build_id);
        if (it != behaviors.end()) box->behavior = it->second;
        {
            std::lock_guard<std::mutex> g(mu_);
            boxes_[pair] = box;
        }
        return platform::Status{};
    }

    void stop(supervisor::PairId pair) {
        std::shared_ptr<EndpointBox> box;
        {
            std::lock_guard<std::mutex> g(mu_);
            auto it = boxes_.find(pair);
            if (it == boxes_.end()) return;
            box = it->second;
            boxes_.erase(it);
        }
        std::lock_guard<std::mutex> bg(box->mu);
        box->stopped = true;
        box->srv_conn.reset();
        box->win_conn.reset();
    }

    std::shared_ptr<EndpointBox> get(supervisor::PairId pair) {
        std::lock_guard<std::mutex> g(mu_);
        auto it = boxes_.find(pair);
        return it == boxes_.end() ? nullptr : it->second;
    }

    // Performs real L6 Core.schema client_handshake <-> accept_hello across local_pair() for server & window.
    void run_startup(supervisor::PairId pair) {
        auto box = get(pair);
        CHECK(box != nullptr);
        const AppBehavior beh = box->behavior;

        if (beh.mode == AppMode::crash_start) {
            box->srv_conn.reset();
            box->win_conn.reset();
            drain_role_events(pair, supervisor::AppRole::server, 1);
            return;
        }

        // 1) Server handshake (may deliberately trigger version mismatch).
        {
            platform::Status app_s;
            interface::Hello h{interface::Side::server, beh.iface_major, beh.iface_minor, beh.iface_minor,
                               interface::schema_build(), {1}};
            std::thread t([&] { app_s = box->srv_session.client_handshake(box->srv_conn, h); });
            supervisor::AppEvent ev;
            (void)peer_ref_->step_receive(pair, supervisor::AppRole::server, ev);
            t.join();
            std::vector<supervisor::AppEvent> q{ev};
            peer_ref_->enqueue_events(q);
            if (!app_s.ok()) return;
        }

        // 2) Window handshake.
        {
            platform::Status app_s;
            interface::Hello h{interface::Side::window, beh.iface_major, beh.iface_minor, beh.iface_minor,
                               interface::schema_build(), {1}};
            std::thread t([&] { app_s = box->win_session.client_handshake(box->win_conn, h); });
            supervisor::AppEvent ev;
            (void)peer_ref_->step_receive(pair, supervisor::AppRole::window, ev);
            t.join();
            std::vector<supervisor::AppEvent> q{ev};
            peer_ref_->enqueue_events(q);
            if (!app_s.ok()) return;
        }
        box->handshake_ok = true;

        if (beh.mode == AppMode::hang_start) {
            return;  // Server & window stop making progress before check completes.
        }

        // 3) Server self-check over Core.schema Channel message.
        {
            interface::Message m;
            m.kind = interface::MessageKind::channel;
            m.channel.op = interface::ChannelOp::data;
            m.channel.name = "core.self_check";
            const std::string res = (beh.mode == AppMode::fail_check) ? "fail" : "ok";
            m.channel.payload.assign(res.begin(), res.end());
            m.channel.reason = (beh.mode == AppMode::fail_check) ? "self check intentionally failed" : "";
            CHECK_OK(box->srv_session.send(box->srv_conn, m));
            drain_role_events(pair, supervisor::AppRole::server, 1);
            if (beh.mode == AppMode::fail_check) return;
        }

        // 4) Ready from both server & window.
        for (auto role : {supervisor::AppRole::server, supervisor::AppRole::window}) {
            interface::Message m;
            m.kind = interface::MessageKind::ready;
            m.ready.side = (role == supervisor::AppRole::server) ? interface::Side::server : interface::Side::window;
            m.ready.detail = "ready";
            auto& sess = (role == supervisor::AppRole::server) ? box->srv_session : box->win_session;
            auto& conn = (role == supervisor::AppRole::server) ? box->srv_conn : box->win_conn;
            CHECK_OK(sess.send(conn, m));
            drain_role_events(pair, role, 1);
        }

        // 5) Initial window surface carrying a real Handle (omitted in no_surface bug mode).
        if (beh.mode != AppMode::no_surface) {
            platform::Handle sa, sb;
            CHECK_OK(platform::local_pair(sa, sb));
            interface::Message m;
            m.kind = interface::MessageKind::surface;
            m.surface.frame_number = beh.surface_handle;
            m.surface.width_px = 1280;
            m.surface.height_px = 720;
            m.surface.kind = interface::SurfaceKind::shm;
            m.handle = std::move(sa);
            CHECK_OK(box->win_session.send(box->win_conn, m));
            drain_role_events(pair, supervisor::AppRole::window, 1);
        }
    }

    void send_heartbeats(supervisor::PairId pair, bool include_server = true, bool include_window = true) {
        auto box = get(pair);
        if (!box || !box->handshake_ok) return;
        if (include_server && box->srv_conn.valid()) {
            interface::Message m;
            m.kind = interface::MessageKind::heartbeat;
            m.heartbeat.side = interface::Side::server;
            m.heartbeat.round = box->hb_round++;
            CHECK_OK(box->srv_session.send(box->srv_conn, m));
            drain_role_events(pair, supervisor::AppRole::server, 1);
        }
        if (include_window && box->win_conn.valid()) {
            interface::Message m;
            m.kind = interface::MessageKind::heartbeat;
            m.heartbeat.side = interface::Side::window;
            m.heartbeat.round = box->hb_round++;
            CHECK_OK(box->win_session.send(box->win_conn, m));
            drain_role_events(pair, supervisor::AppRole::window, 1);
        }
    }

    void crash_window(supervisor::PairId pair) {
        auto box = get(pair);
        CHECK(box != nullptr);
        box->win_conn.reset();
        drain_role_events(pair, supervisor::AppRole::window, 1);
    }

    platform::Status handle_handover(supervisor::PairId pair, std::vector<std::uint8_t>& out) {
        auto box = get(pair);
        if (!box || !box->handshake_ok || !box->srv_conn.valid()) {
            return platform::Status{Code::not_found, 0, "server unavailable for handover"};
        }
        // Core asks server for handover, draining any queued core.state idle/active notices first!
        CHECK_OK(peer_ref_->send_handover_prompt(pair));
        interface::Message prompt;
        for (;;) {
            CHECK_OK(box->srv_session.recv(box->srv_conn, prompt));
            if (prompt.kind == interface::MessageKind::channel && prompt.channel.name == "core.state") continue;
            break;
        }
        CHECK(prompt.kind == interface::MessageKind::handover);

        interface::Message reply;
        reply.kind = interface::MessageKind::handover;
        reply.handover.side = interface::Side::server;
        reply.handover.generation = 1;
        reply.handover.payload.assign(box->behavior.handover_tag.begin(), box->behavior.handover_tag.end());
        CHECK_OK(box->srv_session.send(box->srv_conn, reply));

        supervisor::AppEvent ev;
        CHECK_OK(peer_ref_->step_receive(pair, supervisor::AppRole::server, ev));
        CHECK(ev.kind == supervisor::AppEvent::Kind::handover);
        out = std::move(ev.bytes);
        return platform::Status{};
    }

    std::string recv_app_channel(supervisor::PairId pair) {
        auto box = get(pair);
        CHECK(box != nullptr && box->srv_conn.valid());
        interface::Message msg;
        for (;;) {
            CHECK_OK(box->srv_session.recv(box->srv_conn, msg));
            if (msg.kind == interface::MessageKind::channel && msg.channel.name == "core.state") continue;
            break;
        }
        CHECK(msg.kind == interface::MessageKind::channel && msg.channel.name == "app.rpc");
        return std::string(msg.channel.payload.begin(), msg.channel.payload.end());
    }

private:
    void drain_role_events(supervisor::PairId pair, supervisor::AppRole role, int count) {
        std::vector<supervisor::AppEvent> batch;
        for (int i = 0; i < count; ++i) {
            supervisor::AppEvent ev;
            (void)peer_ref_->step_receive(pair, role, ev);
            batch.push_back(std::move(ev));
        }
        peer_ref_->enqueue_events(batch);
    }

    supervisor::InterfaceAppPeer*& peer_ref_;
    std::mutex mu_;
    std::map<supervisor::PairId, std::shared_ptr<EndpointBox>> boxes_;
};

class SwitchingUdp final : public link::DatagramTransport {
public:
    link::UdpSocket first, second;
    bool use_second = false;
    link::Status send(const link::Endpoint& to, const std::uint8_t* data, std::size_t size) override {
        return (use_second ? second : first).send(to, data, size);
    }
    link::Status receive(link::Endpoint& from, std::vector<std::uint8_t>& out, bool& got) override {
        return (use_second ? second : first).receive(from, out, got);
    }
};

template <typename Pred>
bool pump_link_until(link::Session& cli, link::Session& srv, Pred pred, int max_rounds = 100) {
    for (int i = 0; i < max_rounds; ++i) {
        CHECK(cli.tick().ok());
        CHECK(srv.tick().ok());
        if (pred()) return true;
        std::this_thread::sleep_for(std::chrono::milliseconds(2));
    }
    return pred();
}

void verify_held_alive(const supervisor::CoreHeldHostAdapter& held_host, supervisor::PairId active_pair,
                       const std::string& expected_token) {
    const auto* handles = held_host.pair_handles(active_pair);
    CHECK(handles != nullptr && handles->size() >= 2);
    const char ping[] = "ping\n";
    CHECK_OK(platform::write_all((*handles)[0], ping, sizeof(ping) - 1));
    std::string reply;
    char ch = 0;
    for (int i = 0; i < 256; ++i) {
        std::size_t got = 0;
        CHECK_OK(platform::read_some((*handles)[1], &ch, 1, got));
        if (got == 0) break;
        if (ch == '\r') continue;
        reply.push_back(ch);
        if (ch == '\n') break;
    }
    CHECK(reply == "pong:" + expected_token + "\n");
}

supervisor::AppPackage make_pkg(const std::string& tag, std::uint32_t maj = 1, std::uint32_t min = 0) {
    supervisor::AppPackage pkg;
    pkg.schema = {maj, min};
    pkg.server_bytes = "nexus-srv-" + tag;
    pkg.window_bytes = "nexus-win-" + tag;
    pkg.signature = "sig:" + supervisor::hash_package(pkg);
    return pkg;
}

void run_kernel_acceptance() {
    const fs::path root = fs::current_path() / "kernel_acc_root";
    fs::remove_all(root);
    fs::create_directories(root);

    AccClock clock;

    // 1. Layer 3 durable record adapters + Layer 5 real OS held child!
    supervisor::CoreHeldTableAdapter held_table(root.string());
    held::Manager held_mgr;
    CHECK_OK(held_mgr.open(&held_table));

    held::Epoch boot_ep = 0;
    CHECK_OK(held_mgr.begin_app(boot_ep));
    held::SpawnRequest hreq;
    hreq.kind = "ai-driver";
    hreq.argv = {g_self_path, "held-worker"};
    hreq.channels.push_back(held::ChannelSpec{{0}, "stdin", {}, {}});
    hreq.channels.push_back(held::ChannelSpec{{1}, "stdout", {}, {}});
    held::HeldInfo held_info;
    CHECK_OK(held_mgr.spawn(hreq, held_info));
    CHECK(held_info.record.state == held::State::running && !held_info.record.token.empty());
    const std::string held_token = held_info.record.token;
    const std::int64_t held_pid = held_info.record.pid;

    supervisor::CoreRecordStoreAdapter rec_store(root.string());
    supervisor::CoreHeldHostAdapter held_host(held_mgr);

    // 2. Layer 4 real loopback PQ 256-bit AES-256-OCB3 connection with open named channels!
    std::vector<std::uint8_t> pq_key(32);
    for (std::size_t i = 0; i < 32; ++i) pq_key[i] = static_cast<std::uint8_t>(0xA0u + i);
    link::Aes256OcbCipher cli_cipher, srv_cipher;
    CHECK(link::Aes256OcbCipher::create(pq_key, cli_cipher).ok());
    CHECK(link::Aes256OcbCipher::create(pq_key, srv_cipher).ok());

    // Refuse non-256-bit key on Core PQ connection.
    link::Aes256OcbCipher bad_cipher;
    CHECK(!link::Aes256OcbCipher::create(std::vector<std::uint8_t>(16, 1), bad_cipher).ok());

    link::UdpSocket srv_sock;
    SwitchingUdp cli_port;
    CHECK(srv_sock.open_bound("127.0.0.1", 0).ok());
    CHECK(cli_port.first.open_bound("127.0.0.1", 0).ok());
    CHECK(cli_port.second.open_bound("127.0.0.1", 0).ok());
    CHECK(cli_port.first.local_port() != cli_port.second.local_port());

    link::SessionOptions srv_lopt;
    srv_lopt.role = link::Role::server;
    srv_lopt.initial_rto_ms = 30;
    srv_lopt.max_rto_ms = 120;
    link::SessionOptions cli_lopt;
    cli_lopt.role = link::Role::client;
    cli_lopt.peer = link::Endpoint{"127.0.0.1", srv_sock.local_port()};
    cli_lopt.initial_rto_ms = 30;
    cli_lopt.max_rto_ms = 120;

    link::Session link_srv(srv_lopt, srv_cipher, srv_sock, link::system_clock());
    link::Session link_cli(cli_lopt, cli_cipher, cli_port, link::system_clock());

    link::ChannelId cli_rpc = 0, cli_state = 0;
    CHECK(link_cli.open_channel("app.rpc", cli_rpc).ok());
    CHECK(link_cli.open_channel("app.state", cli_state).ok());
    CHECK(pump_link_until(link_cli, link_srv, [&] {
        return link_srv.connected() && link_cli.connected() && link_srv.channels().size() == 2;
    }));

    supervisor::LinkChannelBridge link_bridge(link_srv);
    link::ChannelId srv_rpc = 0, srv_state = 0;
    for (link::ChannelId id : link_srv.channels()) {
        link::ChannelStatus st;
        CHECK(link_srv.channel_status(id, st));
        if (st.name == "app.rpc") srv_rpc = id;
        if (st.name == "app.state") srv_state = id;
    }
    CHECK(srv_rpc != 0 && srv_state != 0);

    // 3. Layer 6 InterfaceAppPeer + Layer 7 Supervisor wired together!
    supervisor::InterfaceAppPeer* peer_ptr = nullptr;
    KernelHarness harness(peer_ptr);
    supervisor::InterfaceAppPeer peer(
        [&](supervisor::PairId p, const std::string& id, const std::string& d, const std::vector<std::uint8_t>& ho,
            platform::Handle s, platform::Handle w) {
            return harness.launch(p, id, d, ho, std::move(s), std::move(w));
        },
        [&](supervisor::PairId p) { harness.stop(p); },
        [&](supervisor::PairId p, std::vector<std::uint8_t>& out) { return harness.handle_handover(p, out); });
    peer_ptr = &peer;

    supervisor::Options sopt;
    sopt.core_version = {1, 0};
    supervisor::Supervisor sup(root.string(), rec_store, held_host, peer, clock, sopt);

    // Place and boot initial last_good build (v1).
    std::string b_v1;
    CHECK_OK(sup.place(make_pkg("v1-good"), b_v1));
    harness.behaviors[b_v1] = {AppMode::healthy, 1, 0, 101, "handover-v1-to-v2"};
    {
        supervisor::SupervisorRecord init_rec;
        init_rec.last_good = b_v1;
        CHECK_OK(rec_store.save(init_rec));
    }
    CHECK_OK(sup.start());
    const supervisor::PairId lg_pair = sup.snapshot().last_good_pair;
    harness.run_startup(lg_pair);
    CHECK_OK(sup.step());
    sup.on_frame_tick();
    CHECK(sup.snapshot().phase == supervisor::Phase::running);
    CHECK(peer.presented_surface() == 101 && peer.presented_pair() == lg_pair);
    verify_held_alive(held_host, lg_pair, held_token);

    // Verify L6 RescueChord guard refuses delivering the rescue chord over real InterfaceAppPeer.
    {
        interface::Input rescue;
        rescue.kind = interface::InputKind::key_down;
        rescue.modifiers = interface::RescueChord{}.modifiers;
        rescue.key_code = interface::RescueChord{}.key_code;
        CHECK(peer.send_input(lg_pair, rescue).code == Code::invalid);
    }

    // Place all 7 broken candidate builds required by docs/design/nexus-2.md acceptance test:
    auto place_broken = [&](const std::string& tag, AppBehavior beh) -> std::string {
        std::string id;
        CHECK_OK(sup.place(make_pkg(tag, beh.iface_major, beh.iface_minor), id));
        harness.behaviors[id] = beh;
        return id;
    };
    const std::string b_crash_start = place_broken("1-crash-start", {AppMode::crash_start, 1, 0, 11, ""});
    const std::string b_hang_start = place_broken("2-hang-start", {AppMode::hang_start, 1, 0, 12, ""});
    const std::string b_fail_check = place_broken("3-fail-check", {AppMode::fail_check, 1, 0, 13, ""});
    const std::string b_bad_ver_peer = place_broken("4a-bad-ver-peer", {AppMode::wrong_iface_ver, 1, 0, 14, ""});
    harness.behaviors[b_bad_ver_peer].iface_minor = 4;  // Manifest says 1.0, peer Hello tries 1.4!
    const std::string b_bad_ver_man = place_broken("4b-bad-ver-man", {AppMode::healthy, 1, 4, 15, ""});
    const std::string b_crash_prob = place_broken("5-crash-probation", {AppMode::crash_probation, 1, 0, 501, ""});
    const std::string b_hang_prob = place_broken("6-hang-probation", {AppMode::hang_probation, 1, 0, 601, ""});
    const std::string b_no_surface = place_broken("7-no-surface", {AppMode::no_surface, 1, 0, 0, ""});

    int link_msg_seq = 1;
    auto verify_link_and_held_intact = [&](const char* stage) {
        const std::string req = std::string("rpc-") + stage + "-" + std::to_string(link_msg_seq++);
        CHECK(link_cli.write_channel(cli_rpc, req.data(), req.size()).ok());
        link::ChannelStatus rpc_st;
        CHECK(pump_link_until(link_cli, link_srv, [&] {
            return link_srv.channel_status(srv_rpc, rpc_st) && rpc_st.readable_bytes >= req.size();
        }));
        CHECK(link_bridge.forward_to_app(srv_rpc, peer, sup.snapshot().active_pair, "app.rpc").ok());
        CHECK(harness.recv_app_channel(sup.snapshot().active_pair) == req);
        CHECK(link_srv.write_channel(srv_state, req.data(), req.size()).ok());
        std::string ack;
        CHECK(pump_link_until(link_cli, link_srv, [&] {
            std::string part;
            if (link_cli.read_channel_string(cli_state, 4096, part).ok()) ack += part;
            return ack.size() >= req.size();
        }));
        CHECK(ack == req);
        verify_held_alive(held_host, sup.snapshot().active_pair, held_token);
        CHECK(link_srv.replay_drops() == 0 && link_srv.auth_drops() == 0);
    };

    // (1) Crashes at start
    CHECK_OK(sup.swap(b_crash_start));
    harness.run_startup(sup.snapshot().candidate_pair);
    CHECK_OK(sup.step());
    CHECK(sup.snapshot().phase == supervisor::Phase::running && sup.is_shunned(b_crash_start));
    CHECK(peer.presented_surface() == 101 && sup.snapshot().last_good == b_v1);
    verify_link_and_held_intact("after-1-crash-start");

    // (2) Hangs at start
    CHECK_OK(sup.swap(b_hang_start));
    harness.run_startup(sup.snapshot().candidate_pair);
    clock.now += sopt.check_timeout_ms + 100;
    CHECK_OK(sup.step());
    CHECK(sup.snapshot().phase == supervisor::Phase::running && sup.is_shunned(b_hang_start));
    CHECK(peer.presented_surface() == 101 && sup.snapshot().last_good == b_v1);
    verify_link_and_held_intact("after-2-hang-start");

    // (3) Fails check
    CHECK_OK(sup.swap(b_fail_check));
    harness.run_startup(sup.snapshot().candidate_pair);
    CHECK_OK(sup.step());
    CHECK(sup.snapshot().phase == supervisor::Phase::running && sup.is_shunned(b_fail_check));
    CHECK(peer.presented_surface() == 101 && sup.snapshot().last_good == b_v1);
    verify_link_and_held_intact("after-3-fail-check");

    // (4a & 4b) Wrong Core.schema version (manifest AND wire Hello)
    CHECK(sup.swap(b_bad_ver_man).code == Code::invalid);
    CHECK_OK(sup.swap(b_bad_ver_peer));
    harness.run_startup(sup.snapshot().candidate_pair);
    CHECK_OK(sup.step());
    CHECK(sup.snapshot().phase == supervisor::Phase::running && sup.is_shunned(b_bad_ver_peer));
    verify_link_and_held_intact("after-4-wrong-version");

    // (7) Presents no surface
    CHECK_OK(sup.swap(b_no_surface));
    harness.run_startup(sup.snapshot().candidate_pair);
    CHECK_OK(sup.step());
    clock.now += sopt.check_timeout_ms + 100;
    CHECK_OK(sup.step());
    CHECK(sup.snapshot().phase == supervisor::Phase::running && sup.is_shunned(b_no_surface));
    CHECK(peer.presented_surface() == 101);
    verify_link_and_held_intact("after-7-no-surface");

    // (5) Crashes during 2-minute probation -> warm rollback at frame boundary
    CHECK_OK(sup.swap(b_crash_prob));
    {
        const supervisor::PairId cid = sup.snapshot().candidate_pair;
        harness.run_startup(cid);
        CHECK_OK(sup.step());
        CHECK(sup.snapshot().phase == supervisor::Phase::ready_to_switch);
        sup.on_frame_tick();
        CHECK(sup.snapshot().phase == supervisor::Phase::probation && peer.presented_surface() == 501);
        for (int t = 0; t < 60000; t += 2000) {
            clock.now += 2000;
            harness.send_heartbeats(cid);
            CHECK_OK(sup.step());
            sup.on_frame_tick();
        }
        harness.crash_window(cid);
        CHECK_OK(sup.step());
        CHECK(sup.snapshot().phase == supervisor::Phase::rollback_pending);
        sup.on_frame_tick();
        CHECK(sup.snapshot().phase == supervisor::Phase::running && sup.is_shunned(b_crash_prob));
        CHECK(peer.presented_surface() == 101 && sup.snapshot().active_pair == lg_pair);
    }
    verify_link_and_held_intact("after-5-crash-probation");

    // (6) Hangs during 2-minute probation (window stalls heartbeats) -> warm rollback at frame boundary
    CHECK_OK(sup.swap(b_hang_prob));
    {
        const supervisor::PairId cid = sup.snapshot().candidate_pair;
        harness.run_startup(cid);
        CHECK_OK(sup.step());
        sup.on_frame_tick();
        CHECK(sup.snapshot().phase == supervisor::Phase::probation && peer.presented_surface() == 601);
        for (int t = 0; t < 60000; t += 2000) {
            clock.now += 2000;
            harness.send_heartbeats(cid);
            CHECK_OK(sup.step());
        }
        for (int t = 0; t < 6000; t += 2000) {
            clock.now += 2000;
            harness.send_heartbeats(cid, true, false);  // server beats, window hung!
            CHECK_OK(sup.step());
            if (sup.snapshot().phase == supervisor::Phase::rollback_pending) break;
        }
        CHECK(sup.snapshot().phase == supervisor::Phase::rollback_pending);
        sup.on_frame_tick();
        CHECK(sup.snapshot().phase == supervisor::Phase::running && sup.is_shunned(b_hang_prob));
        CHECK(peer.presented_surface() == 101 && sup.snapshot().active_pair == lg_pair);
    }
    verify_link_and_held_intact("after-6-hang-probation");

    // 4. Finally: valid v2 upgrade passes check, receives handover bytes, survives client UDP roam during
    //    2-minute probation, adopts the held child, and promotes cleanly!
    std::string b_v2;
    CHECK_OK(sup.place(make_pkg("v2-valid", 1, 0), b_v2));
    harness.behaviors[b_v2] = {AppMode::healthy, 1, 0, 202, "handover-v2"};
    CHECK_OK(sup.swap(b_v2));
    {
        const supervisor::PairId v2_pair = sup.snapshot().candidate_pair;
        auto v2_box = harness.get(v2_pair);
        CHECK(v2_box != nullptr);
        CHECK(std::string(v2_box->received_handover.begin(), v2_box->received_handover.end()) == "handover-v1-to-v2");
        harness.run_startup(v2_pair);
        CHECK_OK(sup.step());
        CHECK(sup.snapshot().phase == supervisor::Phase::ready_to_switch);
        sup.on_frame_tick();
        CHECK(sup.snapshot().phase == supervisor::Phase::probation && peer.presented_surface() == 202);

        // Simulate client roaming to a new UDP port mid-probation without losing channel state.
        cli_port.use_second = true;
        CHECK(link_cli.write_channel(cli_rpc, "roam-probe", 10).ok());
        link::ChannelStatus st_roam;
        CHECK(pump_link_until(link_cli, link_srv, [&] {
            return link_srv.roams() >= 1 && link_srv.channel_status(srv_rpc, st_roam) &&
                   st_roam.readable_bytes >= 10;
        }));
        std::string roam_txt;
        CHECK(link_srv.read_channel_string(srv_rpc, 64, roam_txt).ok() && roam_txt == "roam-probe");

        for (int t = 0; t < sopt.probation_ms; t += 2000) {
            clock.now += 2000;
            harness.send_heartbeats(v2_pair);
            CHECK_OK(sup.step());
            sup.on_frame_tick();
        }
        clock.now += 2000;
        harness.send_heartbeats(v2_pair);
        CHECK_OK(sup.step());
        CHECK(sup.snapshot().phase == supervisor::Phase::running);
        CHECK(sup.snapshot().last_good == b_v2);
        CHECK(sup.snapshot().active_pair == v2_pair);
        CHECK(link_srv.roams() >= 1);
    }
    verify_link_and_held_intact("after-v2-promote");

    // 5. Verify durable Layer 3 CoreRecord on disk holds v2 last_good, all shunned builds, & live held child!
    record::CoreRecord disk_rec;
    CHECK_OK(record::load(root.string(), disk_rec));
    CHECK(disk_rec.last_good.id == b_v2);
    CHECK(!disk_rec.probation.active);
    CHECK(disk_rec.shun.size() == 7);  // All 7 broken runtime candidates (1, 2, 3, 4a, 7, 5, 6) shunned
    held::HeldInfo final_held;
    CHECK_OK(held_mgr.get(held_info.record.id, final_held));
    CHECK(final_held.record.state == held::State::running && final_held.record.pid == held_pid);

    // Cleanly tear down held worker & sockets.
    held_host.revoke(sup.snapshot().active_pair);
    platform::ExitStatus exit_st;
    CHECK_OK(held_mgr.stop(held_info.record.id, exit_st));
    CHECK_OK(held_mgr.retire(held_info.record.id));
    CHECK_OK(held_mgr.shutdown());
    link_cli.close_channel(cli_rpc);
    link_cli.close_channel(cli_state);
    srv_sock.close();
    cli_port.first.close();
    cli_port.second.close();
    // Verify CoreRecordStoreAdapter 2 MiB handover round-trip & NoClobberUnreadable!
    {
        supervisor::SupervisorRecord max_ho;
        max_ho.last_good = b_v2;
        max_ho.handover.assign(2u << 20, std::uint8_t(0x3Cu));
        CHECK_OK(rec_store.save(max_ho));
        supervisor::SupervisorRecord got_ho;
        CHECK_OK(rec_store.load(got_ho));
        CHECK(got_ho.handover == max_ho.handover);

        const std::string bad_bytes = "UNREADABLE-CORE-RECORD-V99";
        CHECK_OK(platform::durable_replace((root / "record").string(), bad_bytes.data(), bad_bytes.size()));
        supervisor::Supervisor bad_sup(root.string(), rec_store, held_host, peer, clock, sopt);
        CHECK(bad_sup.start().code == Code::invalid);
        CHECK(bad_sup.snapshot().phase == supervisor::Phase::rescue);
        std::string preserved;
        CHECK_OK(platform::read_file((root / "record").string(), 4096, preserved));
        CHECK(preserved == bad_bytes);
    }

    fs::remove_all(root);
}

}  // namespace

int main(int argc, char** argv) {
    if (int r = run_held_worker(argc, argv); r >= 0) return r;
    CHECK_OK(platform::self_path(g_self_path));
    run_kernel_acceptance();
    return check::finish("kernel_acceptance_test");
}

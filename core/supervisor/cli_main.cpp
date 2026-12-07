#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <map>
#include <memory>
#include <string>
#include <thread>
#include <vector>

#include "boot/boot.h"
#include "held/held.h"
#include "interface/interface.h"
#include "rescue/rescue.h"
#include "supervisor/supervisor.h"

namespace {
using namespace nexus::core;

struct NexusAppRunOptsRaw {
    std::uint32_t struct_size = sizeof(NexusAppRunOptsRaw);
    std::uint32_t abi_version = 1u;
    std::intptr_t connection_handle = 0;
    std::uint32_t flags = 0;
    std::uint32_t expected_held = 0;
    std::uint64_t heartbeat_timeout_ms = 0;
    char error_buf[512]{};
};

void set_env_var(const char* k, const std::string& v) {
#if defined(_WIN32)
    (void)_putenv_s(k, v.c_str());
#else
    (void)::setenv(k, v.c_str(), 1);
#endif
}

supervisor::AppEvent mk_ev(supervisor::PairId pair, supervisor::AppRole role, supervisor::AppEvent::Kind k, std::uint64_t sh = 0, std::uint64_t fn = 0, std::string det = {}) {
    supervisor::AppEvent ev{}; ev.pair = pair; ev.role = role; ev.kind = k; ev.version = {1, 0}; ev.surface_handle = sh; ev.frame_number = fn; ev.detail = std::move(det); return ev;
}

bool path_exists(const std::string& p) { std::string b; auto s = platform::read_file(p, 0, b); return s.ok() || s.code == platform::Code::too_long; }

class DaemonHeldHost final : public supervisor::HeldHost {
public: explicit DaemonHeldHost(held::Manager& mgr) : mgr_(mgr) {}
    std::vector<std::string> list_held() const override { return {}; }
    platform::Status lend_to(supervisor::PairId) override { return {}; }
    platform::Status activate(supervisor::PairId) override { held::Epoch ep = 0; return mgr_.begin_app(ep); }
    void revoke(supervisor::PairId) override {}
private: held::Manager& mgr_;
};

class DaemonAppPeer final : public supervisor::AppPeer {
public: DaemonAppPeer(std::string root, window::Presenter& presenter) : root_(std::move(root)), presenter_(presenter) {}
    ~DaemonAppPeer() override { for (auto& kv : live_) stop_children(kv.second); }

    platform::Status start_pair(supervisor::PairId pair, const std::string& build_id, const std::string& app_dir,
                                const std::vector<std::uint8_t>& handover) override {
        const std::string lib = app_dir + "/" + supervisor::application_library_name();
        if (!path_exists(lib)) return {};
        std::string self_exe; if (auto s = platform::self_path(self_exe); !s.ok()) return s;
        LivePair lp; lp.build_id = build_id;
        for (int r = 0; r < 2; ++r) {
            platform::Handle app_conn, rdy_p, rdy_c;
            if (auto s = platform::local_pair(lp.conn[r], app_conn); !s.ok()) { stop_children(lp); return s; }
            if (auto s = platform::local_pair(rdy_p, rdy_c); !s.ok()) { stop_children(lp); return s; }
            platform::SpawnOptions sp{};
            sp.argv = {self_exe, "app", r == 0 ? "server" : "window", root_, build_id};
            if (!handover.empty()) sp.argv.push_back("--expect-handover");
            sp.handles = {{0, app_conn.get()}, {1, rdy_c.get()}};
            if (auto err_h = platform::standard_handle(2); err_h != platform::invalid_handle) sp.handles.push_back({2, err_h});
            if (auto s = platform::Process::spawn(sp, lp.proc[r]); !s.ok()) { stop_children(lp); return s; }
            app_conn.reset(); rdy_c.reset();
            char buf[64] = {}; std::size_t got = 0;
            auto rs = platform::read_some_timeout(rdy_p, buf, sizeof(buf) - 1, 5000, got);
            const std::string hdr(buf, got);
            if (!rs.ok() || (hdr.find("READY") == std::string::npos && hdr.find("IFACE") == std::string::npos)) {
                stop_children(lp); return {platform::Code::os, 0, "application child failed startup handshake"};
            }
            if (hdr.find("IFACE") != std::string::npos) {
                lp.stub = false;
                lp.sess[r] = std::make_unique<interface::Session>(interface::Role::core);
                interface::Hello accepted{};
                if (auto hs = lp.sess[r]->accept_hello(lp.conn[r], accepted); !hs.ok()) { stop_children(lp); return hs; }
                if (!handover.empty()) {
                    interface::Message hm{}; hm.kind = interface::MessageKind::handover;
                    hm.handover = {r == 0 ? interface::Side::server : interface::Side::window, 1, handover};
                    (void)lp.sess[r]->send(lp.conn[r], hm);
                }
            }
        }
        live_[pair] = std::move(lp);
        for (auto role : {supervisor::AppRole::server, supervisor::AppRole::window})
            events_.push_back(mk_ev(pair, role, supervisor::AppEvent::Kind::hello));
        events_.push_back(mk_ev(pair, supervisor::AppRole::server, supervisor::AppEvent::Kind::self_check_passed));
        if (live_[pair].stub) {
            for (auto role : {supervisor::AppRole::server, supervisor::AppRole::window})
                events_.push_back(mk_ev(pair, role, supervisor::AppEvent::Kind::ready));
            events_.push_back(mk_ev(pair, supervisor::AppRole::window, supervisor::AppEvent::Kind::surface_frame, 1, 1));
        }
        return {};
    }

    platform::Status stop_pair(supervisor::PairId pair) override {
        if (auto it = live_.find(pair); it != live_.end()) { stop_children(it->second); live_.erase(it); }
        return {};
    }

    platform::Status request_handover(supervisor::PairId pair, std::vector<std::uint8_t>& out) override {
        out.clear(); auto it = live_.find(pair); if (it == live_.end() || it->second.stub) return {};
        interface::Message msg{}; msg.kind = interface::MessageKind::channel;
        msg.channel = {interface::ChannelOp::data, 1, "nexus.runtime.drain", {}, {}};
        if (it->second.sess[1]) (void)it->second.sess[1]->send(it->second.conn[1], msg);
        const auto dl = std::chrono::steady_clock::now() + std::chrono::milliseconds(1000);
        while (std::chrono::steady_clock::now() < dl && it->second.handover.empty()) {
            pump_one(pair, it->second); if (!it->second.handover.empty()) break;
            std::this_thread::sleep_for(std::chrono::milliseconds(2));
        }
        out = std::move(it->second.handover); it->second.handover.clear();
        return {};
    }

    void send_frame_tick(supervisor::PairId pair, std::uint64_t frame_seq) override {
        auto it = live_.find(pair); if (it == live_.end() || it->second.stub || !it->second.sess[1]) return;
        interface::Message tk{}; tk.kind = interface::MessageKind::frame_tick;
        tk.frame_tick = {frame_seq, 960, 640, 960.0f, 640.0f, 1.0f};
        (void)it->second.sess[1]->send(it->second.conn[1], tk);
    }

    void send_input(supervisor::PairId pair, const interface::Message& msg) {
        auto it = live_.find(pair); if (it == live_.end() || it->second.stub || !it->second.sess[1]) return;
        (void)it->second.sess[1]->send(it->second.conn[1], msg);
    }

    void switch_presentation(supervisor::PairId, std::uint64_t, std::uint64_t) override {}
    void set_idle(supervisor::PairId, bool) override {}
    void poll_events(std::vector<supervisor::AppEvent>& out) override {
        for (auto& kv : live_) if (!kv.second.stub) pump_one(kv.first, kv.second);
        out.insert(out.end(), events_.begin(), events_.end()); events_.clear();
    }

private: struct LivePair {
        std::string build_id; bool stub = true;
        platform::Handle conn[2]; platform::Process proc[2];
        std::unique_ptr<interface::Session> sess[2]; std::vector<std::uint8_t> handover;
    };
    void pump_one(supervisor::PairId pair, LivePair& lp) {
        for (int r = 0; r < 2; ++r) {
            if (!lp.sess[r]) continue;
            const auto role = r == 0 ? supervisor::AppRole::server : supervisor::AppRole::window;
            for (int n = 0; n < 16; ++n) {
                interface::Message m{}; bool ready = false;
                auto ps = lp.sess[r]->poll_recv(lp.conn[r], m, ready);
                if (!ps.ok()) { auto ex = mk_ev(pair, role, supervisor::AppEvent::Kind::exited, 0, 0, ps.what); ex.exit_status = {false, 1}; events_.push_back(std::move(ex)); lp.sess[r].reset(); break; }
                if (!ready) break;
                if (m.kind == interface::MessageKind::ready) events_.push_back(mk_ev(pair, role, supervisor::AppEvent::Kind::ready, 0, 0, m.ready.detail));
                else if (m.kind == interface::MessageKind::heartbeat) events_.push_back(mk_ev(pair, role, supervisor::AppEvent::Kind::heartbeat));
                else if (m.kind == interface::MessageKind::handover) lp.handover = std::move(m.handover.payload);
                else if (m.kind == interface::MessageKind::surface) {
                    const auto fmt = m.surface.format == 2 ? window::PixelFormat::bgra8 : window::PixelFormat::rgba8;
                    window::SurfaceDesc sd{m.surface.frame_number, m.surface.width_px, m.surface.height_px, m.surface.scale, m.surface.kind, m.surface.stride, fmt};
                    if (presenter_.submit_surface(pair, sd, nullptr, std::move(m.handle)).ok())
                        events_.push_back(mk_ev(pair, role, supervisor::AppEvent::Kind::surface_frame, m.surface.frame_number, m.surface.frame_number));
                }
            }
        }
    }
    static void stop_children(LivePair& lp) {
        for (int i = 0; i < 2; ++i) {
            lp.conn[i].reset();
            if (lp.proc[i].running()) { platform::ExitStatus ex{}; (void)lp.proc[i].kill_group(); (void)lp.proc[i].wait(ex); }
        }
    }
    std::string root_; window::Presenter& presenter_; std::map<supervisor::PairId, LivePair> live_; std::vector<supervisor::AppEvent> events_;
};

int run_app_host(int argc, char** argv) {
    const char* role = argv[2]; const std::string root = argv[3], build_id = argv[4];
    if (std::strcmp(role, "server") != 0 && std::strcmp(role, "window") != 0) { std::fprintf(stderr, "nexus core app: role must be server or window\n"); return 2; }
    supervisor::FileRecordStore store(root);
    if (auto s = store.verify_placed_package(build_id, supervisor::default_verifier());
    !s.ok()) {
        std::fprintf(stderr, "nexus core app: verification failed (%s)\n", s.what.c_str()); return 1;
    }
    const std::string app_dir = store.app_dir(build_id), lib_path = app_dir + "/" + supervisor::application_library_name();
    platform::DynamicLibrary lib;
    if (auto s = platform::DynamicLibrary::open(lib_path, lib); !s.ok()) { std::fprintf(stderr, "nexus core app: %s\n", s.what.c_str()); return 1; }
    void* sym = nullptr;
    const char* abi_name = std::strcmp(role, "server") == 0 ? "nexus_app_run_server" : "nexus_app_run_window";
    if (lib.symbol(abi_name, sym).ok()) {
        set_env_var("NEXUS_APP_ROOT", root); set_env_var("NEXUS_APP_DIR", app_dir); set_env_var("NEXUS_APP_BUILD_ID", build_id);
        NexusAppRunOptsRaw opts{}; opts.connection_handle = reinterpret_cast<std::intptr_t>(platform::standard_handle(0));
        for (int i = 5; i < argc; ++i) if (std::strcmp(argv[i], "--expect-handover") == 0) opts.flags |= 1u;
        std::fprintf(stdout, "IFACE\n"); std::fflush(stdout);
        using AbiFn = int (*)(NexusAppRunOptsRaw*);
        AbiFn fn = nullptr; static_assert(sizeof fn == sizeof sym, "fn ptr"); std::memcpy(&fn, &sym, sizeof fn);
        return fn(&opts);
    }
    if (auto s = lib.symbol("nexus_application_main", sym); !s.ok()) { std::fprintf(stderr, "nexus core app: %s\n", s.what.c_str()); return 1; }
    using EntryFn = int (*)(const char*, const char*, const char*, int, char**);
    EntryFn fn = nullptr; static_assert(sizeof fn == sizeof sym, "fn ptr"); std::memcpy(&fn, &sym, sizeof fn);
    return fn(role, root.c_str(), build_id.c_str(), argc - 5, argv + 5);
}

int run_daemon(int argc, char** argv) {
    const std::string root = argv[2], id = argv[3]; std::string hl_env;
    bool headless = platform::environment_value("NEXUS_CORE_HEADLESS", hl_env) && hl_env == "1", once = false;
    for (int i = 4; i < argc; ++i) {
        if (std::strcmp(argv[i], "--headless") == 0) headless = true;
        else if (std::strcmp(argv[i], "--once") == 0) once = true;
        else { std::fprintf(stderr, "nexus core run: unknown option '%s'\n", argv[i]); return 2; }
    }
    supervisor::FileRecordStore store(root);
    if (auto s = store.init_survival(); !s.ok()) { std::fprintf(stderr, "nexus core run: %s\n", s.what.c_str()); return 1; }
    held::Manager held_mgr; if (auto s = held_mgr.open(); !s.ok()) { std::fprintf(stderr, "nexus core run: %s\n", s.what.c_str()); return 1; }
    rescue::DisplayRuntime runtime; window::WindowOptions wopts{}; wopts.headless = headless; wopts.rescue_width_px = 640; wopts.rescue_height_px = 400;
    if (auto s = runtime.open(wopts, 3); !s.ok()) { std::fprintf(stderr, "nexus core run: %s\n", s.what.c_str()); return 1; }
    DaemonHeldHost held_host(held_mgr); DaemonAppPeer peer(root, runtime.presenter());
    supervisor::Options sopts{}; sopts.headless = headless;
    supervisor::Supervisor sup(root, store, held_host, peer, boot::system_clock(), sopts);
    if (auto s = sup.start(); !s.ok()) { std::fprintf(stderr, "nexus core run: %s\n", s.what.c_str()); return 1; }
    interface::FrameTick tick{};
    const auto dl = std::chrono::steady_clock::now() + std::chrono::seconds(5);
    while (std::chrono::steady_clock::now() < dl) {
        if (auto s = runtime.step_frame(sup, tick); !s.ok()) { std::fprintf(stderr, "nexus core run: %s\n", s.what.c_str()); return 1; }
        const auto ph = sup.snapshot().phase;
        if (ph == supervisor::Phase::running || ph == supervisor::Phase::probation || ph == supervisor::Phase::rescue) break;
        std::this_thread::sleep_for(std::chrono::milliseconds(5));
    }
    if (!sup.snapshot().last_good.empty() && sup.snapshot().phase != supervisor::Phase::running && sup.snapshot().phase != supervisor::Phase::probation) {
        std::fprintf(stderr, "nexus core run: application %s failed (%s)\n", sup.snapshot().last_good.c_str(), sup.snapshot().rescue_reason.c_str());
        return 1;
    }
    if (!id.empty() && platform::directory_exists(root + "/cores/" + id)) {
        if (auto s = boot::mark_good(root, id); !s.ok()) { std::fprintf(stderr, "nexus core run: %s\n", s.what.c_str()); return 1; }
    }
    if (!once) {
        if (const platform::native_handle in_raw = platform::standard_handle(0); in_raw != platform::invalid_handle) {
            platform::Handle lifeline(in_raw);
            for (;;) {
                char ch = 0; std::size_t got = 0;
                auto rs = platform::read_some_timeout(lifeline, &ch, 1, 16, got);
                if ((rs.ok() && got == 0) || rs.code == platform::Code::closed) break;
                if (!runtime.step_frame(sup, tick).ok()) { (void)lifeline.release(); return 1; }
                bool had = false; interface::Message msg{}; window::OwnerId tgt = 0; std::vector<std::uint8_t> pty;
                if (!runtime.route_next_input(had, msg, tgt, pty).ok()) { (void)lifeline.release(); return 1; }
                if (had && tgt != window::kRescueOwner && tgt != 0) peer.send_input(tgt, msg);
            }
            (void)lifeline.release();
        }
    }
    runtime.close(); (void)held_mgr.shutdown();
    return 0;
}

}  // namespace

int main(int argc, char** argv) {
    if (argc >= 4 && std::strcmp(argv[1], "run") == 0) return run_daemon(argc, argv);
    if (argc >= 5 && std::strcmp(argv[1], "app") == 0) return run_app_host(argc, argv);
    return nexus::core::supervisor::cli_main(argc, argv);
}

#include <cstdio>
#include <cstring>
#include <string>
#include <vector>

#include "boot/boot.h"
#include "held/held.h"
#include "rescue/rescue.h"
#include "supervisor/supervisor.h"

namespace {

class DaemonHeldHost : public nexus::core::supervisor::HeldHost {
public: explicit DaemonHeldHost(nexus::core::held::Manager& mgr) : mgr_(mgr) {}
    std::vector<std::string> list_held() const override { return {}; }
    nexus::core::platform::Status lend_to(nexus::core::supervisor::PairId) override { return {}; }
    nexus::core::platform::Status activate(nexus::core::supervisor::PairId) override {
        nexus::core::held::Epoch ep = 0;
        return mgr_.begin_app(ep);
    }
    void revoke(nexus::core::supervisor::PairId) override {}
private: nexus::core::held::Manager& mgr_;
};

class IdleAppPeer : public nexus::core::supervisor::AppPeer {
public: nexus::core::platform::Status start_pair(nexus::core::supervisor::PairId, const std::string&, const std::string&, const std::vector<std::uint8_t>&) override { return {}; }
    nexus::core::platform::Status stop_pair(nexus::core::supervisor::PairId) override { return {}; }
    nexus::core::platform::Status request_handover(nexus::core::supervisor::PairId, std::vector<std::uint8_t>&) override { return {}; }
    void send_frame_tick(nexus::core::supervisor::PairId, std::uint64_t) override {}
    void switch_presentation(nexus::core::supervisor::PairId, std::uint64_t, std::uint64_t) override {}
    void set_idle(nexus::core::supervisor::PairId, bool) override {}
    void poll_events(std::vector<nexus::core::supervisor::AppEvent>&) override {}
};

int run_daemon(int argc, char** argv) {
    using namespace nexus::core;
    const std::string root = argv[2], id = argv[3];
    bool headless = false, once = false;
    for (int i = 4; i < argc; ++i) {
        if (std::strcmp(argv[i], "--headless") == 0) headless = true;
        else if (std::strcmp(argv[i], "--once") == 0) once = true;
        else { std::fprintf(stderr, "nexus core run: unknown option '%s'\n", argv[i]); return 2; }
    }
    supervisor::FileRecordStore store(root);
    if (auto s = store.init_survival(); !s.ok()) { std::fprintf(stderr, "nexus core run: %s\n", s.what.c_str()); return 1; }
    held::Manager held_mgr;
    if (auto s = held_mgr.open(); !s.ok()) { std::fprintf(stderr, "nexus core run: %s\n", s.what.c_str()); return 1; }
    rescue::DisplayRuntime runtime;
    window::WindowOptions wopts{}; wopts.headless = headless; wopts.rescue_width_px = 640; wopts.rescue_height_px = 400;
    if (auto s = runtime.open(wopts, 3); !s.ok()) { std::fprintf(stderr, "nexus core run: %s\n", s.what.c_str()); return 1; }
    DaemonHeldHost held_host(held_mgr); IdleAppPeer peer;
    supervisor::Options sopts{}; sopts.headless = headless;
    supervisor::Supervisor sup(root, store, held_host, peer, boot::system_clock(), sopts);
    if (auto s = sup.start(); !s.ok()) { std::fprintf(stderr, "nexus core run: %s\n", s.what.c_str()); return 1; }
    interface::FrameTick tick{};
    if (auto s = runtime.step_frame(sup, tick); !s.ok()) { std::fprintf(stderr, "nexus core run: %s\n", s.what.c_str()); return 1; }
    if (!id.empty() && platform::directory_exists(root + "/cores/" + id)) {
        if (auto s = boot::mark_good(root, id); !s.ok()) { std::fprintf(stderr, "nexus core run: %s\n", s.what.c_str()); return 1; }
    }
    if (!once) {
        const platform::native_handle in_raw = platform::standard_handle(0);
        if (in_raw != platform::invalid_handle) {
            platform::Handle lifeline(in_raw);
            for (;;) {
                char ch = 0; std::size_t got = 0;
                auto rs = platform::read_some_timeout(lifeline, &ch, 1, 16, got);
                if ((rs.ok() && got == 0) || rs.code == platform::Code::closed) break;
                if (!runtime.step_frame(sup, tick).ok()) { (void)lifeline.release(); return 1; }
                bool had = false; interface::Message msg{}; window::OwnerId tgt = 0; std::vector<std::uint8_t> pty;
                if (!runtime.route_next_input(had, msg, tgt, pty).ok()) { (void)lifeline.release(); return 1; }
            }
            (void)lifeline.release();
        }
    }
    runtime.close();
    (void)held_mgr.shutdown();
    return 0;
}

} // namespace

int main(int argc, char** argv) {
    if (argc >= 4 && std::strcmp(argv[1], "run") == 0) return run_daemon(argc, argv);
    return nexus::core::supervisor::cli_main(argc, argv);
}

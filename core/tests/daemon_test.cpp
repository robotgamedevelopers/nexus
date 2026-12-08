// Unit tests of the daemon, `core run` (core/supervisor/daemon.h): it never exits for anything an application or the
// record does, it shows rescue instead, and it marks its own core build good on its own health, whatever the
// application's phase. A fake clock, a fake application peer and a headless window; the record on files in the test's
// own directory. No real time, no sockets, no processes.
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <string>
#include <vector>

#include "boot/boot.h"
#include "check.h"
#include "rescue/rescue.h"
#include "supervisor/daemon.h"
#include "supervisor/supervisor.h"
#include "window/internal.h"

using namespace nexus::core;
using platform::Code;
namespace fs = std::filesystem;

namespace {

class FakeClock : public boot::Clock {
public:
    std::int64_t now = 50000;
    std::int64_t now_ms() override { return now; }
    void sleep_ms(int ms) override { now += ms; }
};

class NoHeld : public supervisor::HeldHost {
public:
    std::vector<std::string> list_held() const override { return {}; }
    platform::Status lend_to(supervisor::PairId) override { return {}; }
    platform::Status activate(supervisor::PairId) override { return {}; }
    void revoke(supervisor::PairId) override {}
};

// Takes every package: these tests are about the daemon, not about signatures.
class AcceptAll : public supervisor::PackageVerifier {
public:
    platform::Status verify(const std::string&, const supervisor::AppPackage&) override { return {}; }
};

// An application that fails to start `failures` times, then starts and says nothing.
class Peer : public supervisor::AppPeer {
public:
    int failures = 1000;
    int starts = 0;
    platform::Status start_pair(supervisor::PairId, const std::string&, const std::string&,
                                const std::vector<std::uint8_t>&) override {
        ++starts;
        if (failures > 0) {
            --failures;
            return {Code::os, 0, "application child failed startup handshake"};
        }
        return {};
    }
    platform::Status stop_pair(supervisor::PairId) override { return {}; }
    platform::Status request_handover(supervisor::PairId, std::vector<std::uint8_t>& out) override {
        out.clear();
        return {};
    }
    void send_frame_tick(supervisor::PairId, std::uint64_t) override {}
    void switch_presentation(supervisor::PairId, std::uint64_t, std::uint64_t) override {}
    void set_idle(supervisor::PairId, bool) override {}
    void poll_events(std::vector<supervisor::AppEvent>&) override {}
};

void write_file(const std::string& path, const std::string& text) {
    std::ofstream(path, std::ios::binary) << text;
}

std::string read_text(const std::string& path) {
    std::string text;
    (void)platform::read_file(path, 1 << 20, text);
    return text;
}

// A root with a placed core build (its id in core_id) and, unless `no_app`, a placed application recorded last_good.
struct Rig {
    std::string root;
    std::string core_id;
    std::string app_id;
    FakeClock clock;
    AcceptAll verifier;
    NoHeld held;
    Peer peer;
    supervisor::FileRecordStore store;
    supervisor::Options options;
    supervisor::Supervisor sup;
    rescue::DisplayRuntime runtime;
    std::FILE* log = nullptr;

    explicit Rig(const std::string& dir, bool no_app = false)
        : root(fs::absolute(dir).string()),
          store(root),
          options(headless_options()),
          sup(root, store, held, peer, clock, options, verifier) {
        fs::remove_all(root);
        fs::create_directories(root);
        write_file(dir + "-core", "a core build\n");
        CHECK_OK(boot::install(root, dir + "-core", core_id));
        if (!no_app) {
            supervisor::AppPackage pkg;
            pkg.server_bytes = "server";
            pkg.window_bytes = "window";
            CHECK_OK(supervisor::place_package(root, store, verifier, pkg, app_id));
            supervisor::SupervisorRecord rec;
            rec.last_good = app_id;
            CHECK_OK(store.save(rec));
        }
        window::WindowOptions wopts{};
        wopts.headless = true;
        wopts.rescue_width_px = 320;
        wopts.rescue_height_px = 200;
        CHECK_OK(runtime.open(wopts, 3, window::make_headless_backend_host()));
        log = std::fopen((dir + ".log").c_str(), "wb");
    }
    ~Rig() {
        if (log != nullptr) std::fclose(log);
    }

    static supervisor::Options headless_options() {
        supervisor::Options o;
        o.headless = true;
        return o;
    }

    supervisor::Daemon daemon() {
        supervisor::DaemonOptions d;
        d.root = root;
        d.core_id = core_id;
        d.mark_after_ms = 1000;
        return supervisor::Daemon(d, sup, peer, runtime, clock, log);
    }

    bool good() const { return fs::exists(root + "/cores/" + core_id + "/good"); }
    bool refused() const { return fs::exists(root + "/cores/" + core_id + "/refused"); }
};

// An application that never starts: the supervisor crash-loops it into rescue, and the daemon stays up and marks its
// own build good on time (the old `core run` exited 1 before its mark, and the launcher refused the core).
void test_bad_application_marks_good() {
    std::printf("-- a bad application: rescue, and the core marked good\n");
    Rig rig("bad_app");
    supervisor::Daemon daemon = rig.daemon();
    daemon.start();
    for (int i = 0; i < 10; ++i) {
        daemon.step();
        rig.clock.now += 16;
    }
    CHECK(rig.sup.snapshot().phase == supervisor::Phase::rescue);
    CHECK(rig.peer.starts >= 3);
    CHECK(!daemon.marked() && !rig.good());
    rig.clock.now += 1000;
    daemon.step();
    CHECK(daemon.marked() && rig.good() && !rig.refused());
    // It keeps running frames in rescue: nothing ends it.
    for (int i = 0; i < 100; ++i) {
        daemon.step();
        rig.clock.now += 16;
    }
    CHECK(rig.sup.snapshot().phase == supervisor::Phase::rescue);
    CHECK(rig.runtime.rescue().active());
}

// The first start of last_good fails once (a slow machine, a passing spawn refusal): tried again, not rescue at once.
void test_one_failed_start_is_retried() {
    std::printf("-- one failed start of last_good: tried again\n");
    Rig rig("retry");
    rig.peer.failures = 1;
    supervisor::Daemon daemon = rig.daemon();
    daemon.start();
    CHECK(rig.sup.snapshot().phase == supervisor::Phase::restarting_last_good);
    CHECK(rig.peer.starts == 1);
    daemon.step();
    CHECK(rig.peer.starts == 2);
    CHECK(rig.sup.snapshot().phase == supervisor::Phase::restarting_last_good);
    CHECK(rig.sup.snapshot().last_good_pair != 0);
    CHECK(rig.sup.snapshot().lg_crashes_in_window == 1);
}

// A record that cannot be read (both slots torn) or is held by another process: rescue, the files untouched, the
// core up and marked good.
void test_unreadable_or_held_record() {
    std::printf("-- an unreadable record, a held record: rescue, up, marked\n");
    {
        Rig rig("unreadable", true);
        const std::string junk(4096, 'x');
        write_file(rig.root + "/record.slot.a", junk);
        write_file(rig.root + "/record.slot.b", junk);
        supervisor::Daemon daemon = rig.daemon();
        daemon.start();
        CHECK(rig.sup.snapshot().phase == supervisor::Phase::rescue);
        rig.clock.now += 1000;
        for (int i = 0; i < 5; ++i) daemon.step();
        CHECK(daemon.marked() && rig.good());
        CHECK(read_text(rig.root + "/record.slot.a") == junk && read_text(rig.root + "/record.slot.b") == junk);
        CHECK(read_text("unreadable.log").find("failed to load supervisor record") != std::string::npos);
    }
    {
        Rig rig("held");
        platform::Lock lock;
        CHECK_OK(platform::Lock::try_acquire(rig.root + "/record.lock", lock));
        supervisor::Daemon daemon = rig.daemon();
        daemon.start();
        CHECK(rig.sup.snapshot().phase == supervisor::Phase::rescue);
        rig.clock.now += 1000;
        daemon.step();
        CHECK(daemon.marked() && rig.good());
    }
}

// The rescue chord with no good build to go back to: the window stays in rescue (it used to end the daemon).
void test_chord_without_good_build_stays() {
    std::printf("-- the chord in rescue with no good build: rescue stays\n");
    Rig rig("chord", true);
    supervisor::Daemon daemon = rig.daemon();
    daemon.start();
    daemon.step();
    CHECK(rig.sup.snapshot().phase == supervisor::Phase::rescue);
    CHECK(rig.runtime.presenter().snapshot().rescue_active);
    CHECK(!rig.runtime.rescue().try_return_to_app().ok());
    for (int i = 0; i < 3; ++i) daemon.step();
    CHECK(rig.runtime.presenter().snapshot().rescue_active && rig.runtime.rescue().active());
}

}  // namespace

int main() {
    test_bad_application_marks_good();
    test_one_failed_start_is_retried();
    test_unreadable_or_held_record();
    test_chord_without_good_build_stays();
    return check::finish("core_daemon_test");
}

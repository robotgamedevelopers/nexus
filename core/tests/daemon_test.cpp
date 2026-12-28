// Unit tests of the daemon, `core run` (core/supervisor/daemon.h): it never exits for anything an application or the
// record does, it shows rescue instead, and it marks its own core build good on its own health, whatever the
// application's phase. A fake clock, a fake application peer and a headless window; the record on files in the test's
// own directory. No real time, no sockets, no processes.
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <string>
#include <vector>

#include "boot/boot.h"
#include "check.h"
#include "rescue/rescue.h"
#include "rescue/terminal.h"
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
    std::vector<supervisor::AppEvent> inbox;  // what the application says, taken at the next step
    void say(supervisor::PairId pair, supervisor::AppRole role, supervisor::AppEvent::Kind kind, const std::string& detail = {}) {
        supervisor::AppEvent ev{};
        ev.pair = pair;
        ev.role = role;
        ev.kind = kind;
        ev.version = supervisor::SchemaVersion{1, 0};
        ev.surface_handle = kind == supervisor::AppEvent::Kind::surface_frame ? 7 : 0;
        ev.detail = detail;
        inbox.push_back(std::move(ev));
    }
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
    void poll_events(std::vector<supervisor::AppEvent>& out) override {
        out.swap(inbox);
        inbox.clear();
    }
};

// A terminal that prints a prompt when started and keeps what is typed.
class FakeTerminal : public rescue::RescueTerminal {
public:
    int starts = 0;
    bool alive = false;
    bool refuse = false;
    std::string typed;
    std::string pending;
    platform::Status start(std::uint16_t, std::uint16_t) override {
        ++starts;
        if (refuse) return {Code::os, 0, "no terminal on this machine"};
        alive = true;
        pending = "$ ";
        return {};
    }
    bool running() override { return alive; }
    void read(std::vector<std::uint8_t>& out) override {
        out.insert(out.end(), pending.begin(), pending.end());
        pending.clear();
    }
    platform::Status write(const std::vector<std::uint8_t>& bytes) override {
        typed.append(bytes.begin(), bytes.end());
        return {};
    }
};

std::string grid_text(const rescue::Grid& grid) {
    std::string text;
    for (std::uint16_t r = 0; r < grid.rows(); ++r) {
        for (std::uint16_t c = 0; c < grid.cols(); ++c) {
            const std::uint32_t cp = grid.cell(c, r).cp;
            text += cp < 0x80 ? static_cast<char>(cp) : '?';
        }
        text += '\n';
    }
    return text;
}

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

    supervisor::Daemon daemon(rescue::RescueTerminal* terminal = nullptr) {
        supervisor::DaemonOptions d;
        d.root = root;
        d.core_id = core_id;
        d.mark_after_ms = 1000;
        return supervisor::Daemon(d, sup, peer, runtime, clock, log, nullptr, terminal);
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

// Rescue has a shell behind it: started when rescue shows, its output in the view, what is typed sent to it; started
// again (at most once a second) when it ends. With no terminal on the machine, the view says so, once.
void test_rescue_shell() {
    std::printf("-- rescue: a shell behind the view\n");
    {
        Rig rig("shell", true);
        FakeTerminal term;
        supervisor::Daemon daemon = rig.daemon(&term);
        daemon.start();
        daemon.step();
        CHECK(rig.sup.snapshot().phase == supervisor::Phase::rescue);
        CHECK(term.starts == 1 && term.alive);
        daemon.step();
        CHECK(grid_text(rig.runtime.rescue().grid()).rfind("$ ", 0) == 0);
        window::WindowEvent ev{};
        ev.kind = interface::InputKind::text;
        std::memcpy(ev.text, "ls", 2);
        ev.text_len = 2;
        CHECK_OK(rig.runtime.presenter().inject_event(ev));
        window::WindowEvent enter{};
        enter.kind = interface::InputKind::key_down;
        enter.key_sym = 13;
        CHECK_OK(rig.runtime.presenter().inject_event(enter));
        daemon.step();
        CHECK(term.typed == "ls\r");
        term.alive = false;
        daemon.step();
        CHECK(grid_text(rig.runtime.rescue().grid()).find("[the shell ended]") != std::string::npos);
        CHECK(term.starts == 1);
        rig.clock.now += 1000;
        daemon.step();
        CHECK(term.starts == 2 && term.alive);
    }
    {
        Rig rig("noshell", true);
        FakeTerminal term;
        term.refuse = true;
        supervisor::Daemon daemon = rig.daemon(&term);
        daemon.start();
        for (int i = 0; i < 5; ++i) {
            daemon.step();
            rig.clock.now += 1000;
        }
        CHECK(term.starts == 1);
        CHECK(grid_text(rig.runtime.rescue().grid()).find("[no shell: no terminal on this machine") != std::string::npos);
    }
}

// A peer whose pairs pass their check at once and answer every heartbeat: healthy applications.
class HealthyPeer : public Peer {
public:
    std::vector<supervisor::AppEvent> inbox;
    std::vector<supervisor::PairId> live;
    platform::Status start_pair(supervisor::PairId pair, const std::string&, const std::string&,
                                const std::vector<std::uint8_t>&) override {
        ++starts;
        live.push_back(pair);
        for (auto role : {supervisor::AppRole::server, supervisor::AppRole::window}) {
            push(pair, role, supervisor::AppEvent::Kind::hello);
            push(pair, role, supervisor::AppEvent::Kind::ready);
        }
        push(pair, supervisor::AppRole::server, supervisor::AppEvent::Kind::self_check_passed);
        supervisor::AppEvent surface{};
        surface.pair = pair;
        surface.role = supervisor::AppRole::window;
        surface.kind = supervisor::AppEvent::Kind::surface_frame;
        surface.surface_handle = 100 + pair;
        inbox.push_back(surface);
        return {};
    }
    void poll_events(std::vector<supervisor::AppEvent>& out) override {
        for (supervisor::PairId pair : live) {
            push(pair, supervisor::AppRole::server, supervisor::AppEvent::Kind::heartbeat);
            push(pair, supervisor::AppRole::window, supervisor::AppEvent::Kind::heartbeat);
        }
        out.swap(inbox);
        inbox.clear();
    }
    platform::Status stop_pair(supervisor::PairId pair) override {
        for (auto it = live.begin(); it != live.end(); ++it) {
            if (*it == pair) {
                live.erase(it);
                break;
            }
        }
        return {};
    }
    void push(supervisor::PairId pair, supervisor::AppRole role, supervisor::AppEvent::Kind kind) {
        supervisor::AppEvent ev{};
        ev.pair = pair;
        ev.role = role;
        ev.kind = kind;
        ev.version = supervisor::SchemaVersion{1, 0};
        inbox.push_back(ev);
    }
};

// The control verbs (what `core swap`, `core rollback`, ... send to a running daemon) act on the running supervisor:
// a swap goes through the check and probation, never straight to last_good; a rollback steps back; a queued swap
// (swap.next, written while no daemon ran) is taken once the supervisor is idle.
void test_control_verbs() {
    std::printf("-- control: swap through probation, rollback, shun, a queued swap\n");
    const std::string dir = "control";
    const std::string root = fs::absolute(dir).string();
    fs::remove_all(root);
    fs::create_directories(root);
    FakeClock clock;
    AcceptAll verifier;
    NoHeld held;
    HealthyPeer peer;
    supervisor::FileRecordStore store(root);
    supervisor::Options options;
    options.headless = true;
    options.probation_ms = 2000;
    supervisor::Supervisor sup(root, store, held, peer, clock, options, verifier);
    rescue::DisplayRuntime runtime;
    window::WindowOptions wopts{};
    wopts.rescue_width_px = 320;
    wopts.rescue_height_px = 200;
    CHECK_OK(runtime.open(wopts, 3, window::make_headless_backend_host()));
    auto place = [&](const std::string& tag) {
        supervisor::AppPackage pkg;
        pkg.server_bytes = "server-" + tag;
        pkg.window_bytes = "window-" + tag;
        std::string id;
        CHECK_OK(supervisor::place_package(root, store, verifier, pkg, id));
        return id;
    };
    // (Each build placed just before it is used: placing collects builds the record does not name, review M4.)
    const std::string a = place("a");
    supervisor::SupervisorRecord rec;
    rec.last_good = a;
    CHECK_OK(store.save(rec));
    const std::string c = place("c");
    // A swap queued while no daemon ran.
    CHECK_OK(platform::durable_replace(root + "/swap.next", (c + "\n").data(), c.size() + 1));
    supervisor::DaemonOptions d;
    d.root = root;
    supervisor::Daemon daemon(d, sup, peer, runtime, clock, nullptr);
    daemon.start();
    CHECK(fs::exists(root + "/swap.next"));
    for (int i = 0; i < 4; ++i) {
        clock.now += 100;
        daemon.step();
    }
    CHECK(sup.snapshot().phase == supervisor::Phase::probation && sup.snapshot().candidate == c);
    CHECK(sup.snapshot().last_good == a);
    CHECK(fs::exists(root + "/swap.inflight"));
    clock.now += 2500;
    daemon.step();
    CHECK(sup.snapshot().phase == supervisor::Phase::running && sup.snapshot().last_good == c);
    CHECK(!fs::exists(root + "/swap.next") && !fs::exists(root + "/swap.inflight"));

    CHECK(daemon.control("status").rfind("ok phase=running last_good=" + c, 0) == 0);
    const std::string b = place("b");
    const std::string swapped = daemon.control("swap " + b);
    CHECK(swapped.rfind("ok swapping to " + b, 0) == 0);
    CHECK(daemon.control("swap " + b).rfind("error ", 0) == 0);  // busy: one swap at a time
    clock.now += 100;
    daemon.step();
    CHECK(sup.snapshot().phase == supervisor::Phase::probation && sup.snapshot().last_good == c);
    clock.now += 2500;
    daemon.step();
    CHECK(sup.snapshot().last_good == b);
    CHECK(daemon.control("rollback").rfind("ok rolling back", 0) == 0);
    for (int i = 0; i < 3; ++i) {
        clock.now += 1500;
        daemon.step();
    }
    CHECK(sup.snapshot().last_good == c && sup.snapshot().phase == supervisor::Phase::running);
    CHECK(daemon.control("shun " + c).rfind("error ", 0) == 0);  // it runs: roll back instead
    CHECK(daemon.control("shun " + a + " it was bad").rfind("ok shunned " + a, 0) == 0);
    CHECK(sup.is_shunned(a));
    CHECK(daemon.control("unshun " + a).rfind("ok unshunned", 0) == 0);
    CHECK(daemon.control("rescue").rfind("ok rescue", 0) == 0);
    CHECK(sup.snapshot().phase == supervisor::Phase::rescue);
    CHECK(daemon.control("last-good").rfind("ok restarting last_good " + c, 0) == 0);
    CHECK(daemon.control("bogus").rfind("error unknown request", 0) == 0);
}

void test_queued_swap_survives_restart() {
    std::printf("-- a queued swap survives restart and leaves the next request pending\n");
    const std::string root = fs::absolute("queued-restart").string();
    fs::remove_all(root);
    fs::create_directories(root);
    FakeClock clock;
    AcceptAll verifier;
    NoHeld held;
    supervisor::FileRecordStore store(root);
    supervisor::Options options;
    options.headless = true;
    options.probation_ms = 2000;
    auto place = [&](const std::string& tag) {
        supervisor::AppPackage pkg;
        pkg.server_bytes = "server-" + tag;
        pkg.window_bytes = "window-" + tag;
        std::string id;
        CHECK_OK(supervisor::place_package(root, store, verifier, pkg, id));
        return id;
    };
    auto queue = [&](const std::string& id) {
        const std::string text = id + "\n";
        CHECK_OK(platform::durable_replace(root + "/swap.next", text.data(), text.size()));
    };
    const std::string a = place("a");
    supervisor::SupervisorRecord rec;
    rec.last_good = a;
    CHECK_OK(store.save(rec));
    const std::string b = place("b");
    queue(b);
    std::string c;

    for (const bool restart : {false, true}) {
        HealthyPeer peer;
        supervisor::Supervisor sup(root, store, held, peer, clock, options, verifier);
        rescue::DisplayRuntime runtime;
        window::WindowOptions wopts{};
        wopts.rescue_width_px = 320;
        wopts.rescue_height_px = 200;
        CHECK_OK(runtime.open(wopts, 3, window::make_headless_backend_host()));
        supervisor::DaemonOptions d;
        d.root = root;
        supervisor::Daemon daemon(d, sup, peer, runtime, clock, nullptr);
        daemon.start();
        for (int i = 0; i < 4; ++i) {
            clock.now += 100;
            daemon.step();
        }
        CHECK(sup.snapshot().phase == supervisor::Phase::probation);
        CHECK(sup.snapshot().candidate == b && sup.snapshot().last_good == a);
        CHECK(read_text(root + "/swap.inflight") == b + "\n");
        if (!restart) {
            c = place("c");
            queue(c);
            continue;
        }

        CHECK(read_text(root + "/swap.next") == c + "\n");
        {
            platform::Lock place_lock;
            CHECK_OK(platform::Lock::try_acquire(root + "/apps/place.lock", place_lock));
            clock.now += 2500;
            daemon.step();
            CHECK(sup.snapshot().last_good == b);
            CHECK(read_text(root + "/swap.inflight") == b + "\n");
        }
        daemon.step();
        CHECK(read_text(root + "/swap.next") == c + "\n");
        CHECK(!fs::exists(root + "/swap.inflight"));

        for (int i = 0; i < 4; ++i) {
            clock.now += 100;
            daemon.step();
        }
        CHECK(sup.snapshot().phase == supervisor::Phase::probation);
        CHECK(sup.snapshot().candidate == c && sup.snapshot().last_good == b);
        clock.now += 2500;
        daemon.step();
        CHECK(sup.snapshot().last_good == c);
        CHECK(!fs::exists(root + "/swap.next") && !fs::exists(root + "/swap.inflight"));
    }
}

// A record store on files that refuses every save while `full` (a full disk with its ballast spent).
class FullableStore : public supervisor::RecordStore {
public:
    explicit FullableStore(supervisor::FileRecordStore& inner) : inner_(inner) {}
    bool full = false;
    int refused = 0;
    platform::Status load(supervisor::SupervisorRecord& out) override { return inner_.load(out); }
    platform::Status save(const supervisor::SupervisorRecord& record) override {
        if (full) {
            ++refused;
            return {Code::os, 28, "write: No space left on device"};
        }
        return inner_.save(record);
    }
    bool build_placed(const std::string& root, const std::string& id) const override { return inner_.build_placed(root, id); }
    platform::Status read_build_manifest(const std::string& root, const std::string& id,
                                         supervisor::SchemaVersion& out) const override {
        return inner_.read_build_manifest(root, id, out);
    }
    platform::Status read_build_manifest_info(const std::string& root, const std::string& id,
                                              supervisor::ManifestInfo& out) const override {
        return inner_.read_build_manifest_info(root, id, out);
    }
    platform::Status verify_build_placed(const std::string& root, const std::string& id,
                                         supervisor::PackageVerifier& verifier) const override {
        return inner_.verify_build_placed(root, id, verifier);
    }

private:
    supervisor::FileRecordStore& inner_;
};

// The promotion's save fails (a full disk): the candidate stays in probation, the save is tried again each second,
// the daemon runs on; once the disk has room the candidate is promoted. (It used to end the daemon.)
void test_promotion_save_retried() {
    std::printf("-- a promotion whose save fails: retried, the daemon up\n");
    const std::string root = fs::absolute("promote").string();
    fs::remove_all(root);
    fs::create_directories(root);
    FakeClock clock;
    AcceptAll verifier;
    NoHeld held;
    HealthyPeer peer;
    supervisor::FileRecordStore files(root);
    FullableStore store(files);
    supervisor::Options options;
    options.headless = true;
    options.probation_ms = 2000;
    supervisor::Supervisor sup(root, store, held, peer, clock, options, verifier);
    rescue::DisplayRuntime runtime;
    window::WindowOptions wopts{};
    wopts.rescue_width_px = 320;
    wopts.rescue_height_px = 200;
    CHECK_OK(runtime.open(wopts, 3, window::make_headless_backend_host()));
    auto place = [&](const std::string& tag) {
        supervisor::AppPackage pkg;
        pkg.server_bytes = "server-" + tag;
        pkg.window_bytes = "window-" + tag;
        std::string id;
        CHECK_OK(supervisor::place_package(root, files, verifier, pkg, id));
        return id;
    };
    const std::string a = place("a");
    supervisor::SupervisorRecord rec;
    rec.last_good = a;
    CHECK_OK(files.save(rec));
    supervisor::DaemonOptions d;
    d.root = root;
    supervisor::Daemon daemon(d, sup, peer, runtime, clock, nullptr);
    daemon.start();
    for (int i = 0; i < 3; ++i) {
        clock.now += 100;
        daemon.step();
    }
    const std::string b = place("b");
    CHECK(daemon.control("swap " + b).rfind("ok ", 0) == 0);
    clock.now += 100;
    daemon.step();
    CHECK(sup.snapshot().phase == supervisor::Phase::probation);
    store.full = true;
    for (int i = 0; i < 5; ++i) {
        clock.now += 1000;
        daemon.step();
    }
    CHECK(store.refused >= 3);
    CHECK(sup.snapshot().phase == supervisor::Phase::probation && sup.snapshot().last_good == a);
    store.full = false;
    clock.now += 1000;
    daemon.step();
    CHECK(sup.snapshot().phase == supervisor::Phase::running && sup.snapshot().last_good == b);
    supervisor::SupervisorRecord disk;
    CHECK_OK(files.load(disk));
    CHECK(disk.last_good == b && disk.shun.empty());
}


void test_mark_good_retries_after_error() {
    std::printf("-- H3: mark_good retries after a non-busy error instead of giving up permanently\n");
    Rig rig("mark-retry-root", true);
    const std::string cdir = rig.root + "/cores/" + rig.core_id;
    // Block `good` with a directory so durable_replace fails with a non-busy error (EISDIR/EACCES).
    fs::create_directories(cdir + "/good");

    supervisor::DaemonOptions dopts;
    dopts.root = rig.root;
    dopts.core_id = rig.core_id;
    dopts.mark_after_ms = 100;
    supervisor::Daemon daemon(dopts, rig.sup, rig.peer, rig.runtime, rig.clock, nullptr);
    daemon.start();
    rig.clock.now += 200;
    daemon.step();
    CHECK(!daemon.marked());
    // Clear the blocker and advance past backoff: mark_good must retry and succeed.
    fs::remove_all(cdir + "/good");
    rig.clock.now += 1500;
    daemon.step();
    CHECK(daemon.marked());
    CHECK(fs::is_regular_file(cdir + "/good"));
}

void test_control_channel_keeps_first_client() {
    std::printf("-- M6: ControlChannel::attach preserves a client that connected during open probe\n");
    const std::string sock_dir = "cc-sock";
    fs::remove_all(sock_dir);
    fs::create_directories(sock_dir);
    const std::string ep = supervisor::control_endpoint(sock_dir);
    platform::Listener l;
    CHECK_OK(platform::Listener::listen(ep, l));
    platform::Handle client;
    CHECK_OK(platform::connect_local(ep, client));
    const std::string req = "status\n";
    CHECK_OK(platform::write_all_timeout(client, req.data(), req.size(), 1000));

    Rig rig("cc-rig", true);
    supervisor::DaemonOptions dopts;
    dopts.root = rig.root;
    supervisor::Daemon daemon(dopts, rig.sup, rig.peer, rig.runtime, rig.clock, nullptr);
    daemon.start();

    supervisor::ControlChannel cc;
    CHECK_OK(cc.attach(std::move(l)));
    cc.serve(daemon);

    char buf[256];
    std::size_t got = 0;
    CHECK_OK(platform::read_some_timeout(client, buf, sizeof buf, 1000, got));
    CHECK(got > 0);
    const std::string reply(buf, got);
    CHECK(reply.rfind("ok ", 0) == 0);
    fs::remove_all(sock_dir);
}

void test_control_channel_ignores_partial_command() {
    std::printf("-- control channel skips a command without a newline\n");
    const std::string sock_dir = "cc-partial";
    fs::remove_all(sock_dir);
    fs::create_directories(sock_dir);
    supervisor::ControlChannel channel;
    CHECK_OK(channel.open(sock_dir));

    Rig rig("cc-partial-rig");
    supervisor::Daemon daemon = rig.daemon();
    daemon.start();
    const int starts_before = rig.peer.starts;
    platform::Handle client;
    CHECK_OK(platform::connect_local(supervisor::control_endpoint(sock_dir), client));
    const std::string request = "reload";
    CHECK_OK(platform::write_all_timeout(client, request.data(), request.size(), 1000));
    client.reset();
    channel.serve(daemon);
    CHECK(rig.peer.starts == starts_before);
    fs::remove_all(sock_dir);
}

// A store that opens for seconds is shown as that, with no shell; an open that is refused with its reason, and a shell to
// mend it. Both views go by themselves once the application is there.
void test_the_view_of_a_start_that_waits() {
    using Kind = supervisor::AppEvent::Kind;
    using supervisor::AppRole;
    std::printf("-- a slow open and a refused one are shown, and the view goes by itself\n");
    Rig rig("waiting-view");
    rig.peer.failures = 0;
    supervisor::Daemon daemon = rig.daemon();
    daemon.start();
    const auto pair = [&] { return rig.sup.snapshot().last_good_pair; };
    const auto chord = [&] {
        window::WindowEvent ev{};
        ev.kind = interface::InputKind::key_down;
        ev.key_sym = 'r';
        ev.modifiers = interface::mod::alt | interface::mod::control | interface::mod::shift;
        CHECK_OK(rig.runtime.presenter().inject_event(ev));
        ev.kind = interface::InputKind::key_up;
        CHECK_OK(rig.runtime.presenter().inject_event(ev));
        daemon.step();
    };
    const auto comes_up = [&](bool view_goes = true) {
        const std::vector<std::uint8_t> px(8 * 8 * 4, 0x40);
        CHECK_OK(rig.runtime.presenter().submit_surface(
            pair(), {1, 8, 8, 1.0f, interface::SurfaceKind::shm, 32, window::PixelFormat::rgba8}, px.data()));
        for (const AppRole role : {AppRole::server, AppRole::window}) {
            rig.peer.say(pair(), role, Kind::hello);
            rig.peer.say(pair(), role, Kind::ready);
        }
        rig.peer.say(pair(), AppRole::server, Kind::self_check_passed);
        rig.peer.say(pair(), AppRole::window, Kind::surface_frame);
        for (int i = 0; i < 4; ++i) {
            rig.clock.now += 16;
            daemon.step();
        }
        CHECK(rig.sup.snapshot().phase == supervisor::Phase::running);
        CHECK(rig.runtime.presenter().snapshot().rescue_active != view_goes && rig.runtime.rescue().active() != view_goes);
    };
    for (int s = 0; s < 40; ++s) {
        rig.peer.say(pair(), AppRole::server, Kind::opening);
        rig.clock.now += 1000;
        daemon.step();
        CHECK(rig.runtime.presenter().snapshot().rescue_active == (s >= 1));
        CHECK(!rig.runtime.rescue().active());
        CHECK(rig.runtime.rescue().banner().opening_s == static_cast<std::uint32_t>(s));
    }
    comes_up();

    // It ends, and its next open is refused.
    rig.peer.say(pair(), AppRole::server, Kind::exited);
    daemon.step();
    rig.peer.say(pair(), AppRole::server, Kind::open_refused, "ais.json does not read");
    daemon.step();
    CHECK(rig.sup.snapshot().phase == supervisor::Phase::refused);
    CHECK(rig.runtime.presenter().snapshot().rescue_active && rig.runtime.rescue().active());
    CHECK(std::string(rig.runtime.rescue().banner().reason).find("ais.json does not read") != std::string::npos);
    rig.clock.now += rig.options.refused_retry_ms;
    daemon.step();
    comes_up();

    // The person asks for the shell while it opens: they get it, and it stays until they ask to leave.
    rig.peer.say(pair(), AppRole::server, Kind::exited);
    daemon.step();
    for (int s = 0; s < 3; ++s) {
        rig.peer.say(pair(), AppRole::server, Kind::opening);
        rig.clock.now += 1000;
        daemon.step();
    }
    CHECK(rig.runtime.presenter().snapshot().rescue_active && !rig.runtime.rescue().active());
    chord();
    CHECK(rig.runtime.presenter().snapshot().rescue_active && rig.runtime.rescue().active());
    comes_up(false);
    chord();
    CHECK(!rig.runtime.presenter().snapshot().rescue_active && !rig.runtime.rescue().active());
}

}  // namespace

int main() {
    test_mark_good_retries_after_error();
    test_control_channel_keeps_first_client();
    test_control_channel_ignores_partial_command();
    test_promotion_save_retried();
    test_control_verbs();
    test_queued_swap_survives_restart();
    test_rescue_shell();
    test_bad_application_marks_good();
    test_one_failed_start_is_retried();
    test_unreadable_or_held_record();
    test_chord_without_good_build_stays();
    test_the_view_of_a_start_that_waits();
    return check::finish("core_daemon_test");
}

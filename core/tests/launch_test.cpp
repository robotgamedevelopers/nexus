// Functional tests of the launcher (core/boot, launch): real builds (copies of this program, boot_core.h) started,
// judged and booted back, every refusal, on a real directory tree in the test's own working directory. Time is an
// argument (TestClock); only the lifeline test, which kills a launcher process, waits on real time, bounded.
#include <chrono>
#include <filesystem>
#include <fstream>
#include <thread>

#include "boot/ordered_stop.h"
#include "boot/login_save_notice.h"
#include "boot_core.h"

#if defined(_WIN32)
#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>
#endif
#include "check.h"

using namespace nexus::core;
using platform::Code;
namespace fs = std::filesystem;

namespace {

// Moves only when told to (a hang waited on); otherwise a real millisecond passes and the clock stands still.
class TestClock : public boot::Clock {
public:
    bool moves = false;
    std::int64_t now = 0;
    std::int64_t now_ms() override { return now; }
    void sleep_ms(int ms) override {
        if (moves) {
            now += ms;
        } else {
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
        }
    }
};

std::string root, builds;
TestClock clock_;
boot::LaunchOptions options;
int salt = 0;

std::string text(const std::string& path) {
    std::string out;
    if (!platform::read_file(path, 1 << 20, out).ok()) out.clear();
    return out;
}
std::string link(const char* name) { return text(root + "/" + name).substr(0, 16); }
bool has(const std::string& id, const char* mark) { return fs::exists(root + "/cores/" + id + "/" + mark); }

// A new build (a copy of this program with a salt of its own) installed as current.
std::string install_new() {
    const std::string path = builds + "/" + std::to_string(++salt);
    std::string id;
    CHECK(boot_core::copy_of_self(path, std::to_string(salt)));
    CHECK_OK(boot::install(root, path, id));
    return id;
}

platform::Status launch(const std::string& plan, platform::ExitStatus& ended, bool moves = false) {
    CHECK(boot_core::set_plan(root, plan));
    clock_.moves = moves;
    return boot::launch(root, clock_, options, ended);
}

void first_starts() {
    std::printf("-- first starts\n");
    platform::ExitStatus ended;
    // The very first core: no fallback, and a first start that fails has nothing to boot back to.
    const std::string bad = install_new();
    CHECK_REFUSED(launch("crash", ended), Code::not_found);
    CHECK(has(bad, "tried") && has(bad, "refused") && !fs::exists(root + "/fallback"));
    CHECK(text(root + "/cores/" + bad + "/refused").find("ended (exit code 3) before its first-start-good mark") != std::string::npos);

    // A good first start: marked, promoted.
    const std::string a = install_new();
    CHECK_OK(launch("good", ended));
    CHECK(!ended.signaled && ended.code == 0);
    CHECK(has(a, "tried") && has(a, "good") && !has(a, "refused") && link("fallback") == a && link("current") == a);
    // A start after its first: it is current and good, and simply started.
    CHECK_OK(launch("crash", ended));
    CHECK(ended.code == 0 && link("fallback") == a && !has(a, "refused"));

    // A crash before the mark: refused, the fallback started in its place; `current` is left as it is.
    const std::string b = install_new();
    CHECK_OK(launch("crash", ended));
    CHECK(has(b, "refused") && !has(b, "good") && link("fallback") == a && link("current") == b);
    CHECK(ended.code == 0);  // the fallback's exit
    CHECK_OK(launch("good", ended));  // b is refused: never started again
    CHECK(!has(b, "good") && link("fallback") == a);

    // No mark by the deadline: killed, reaped, refused.
    const std::string c = install_new();
    CHECK_OK(launch("hang", ended, true));
    CHECK(has(c, "refused") && !has(c, "good") && link("fallback") == a);
    CHECK(text(root + "/cores/" + c + "/refused").find("no first-start-good mark within 200 ms") != std::string::npos);

    // A first start cut short once (its `tried` there, no verdict; the launcher or the host died): begun again, not
    // refused, since a power loss is not the build's fault (CoreBoot.tla, SoundNeverRefused).
    const std::string d0 = install_new();
    CHECK(platform::durable_replace(root + "/cores/" + d0 + "/tried", "tried\n", 6).ok());
    CHECK_OK(launch("good", ended));
    CHECK(has(d0, "good") && !has(d0, "refused") && link("fallback") == d0);
    CHECK(text(root + "/cores/" + d0 + "/tried") == "tried 2\n");
    // Three first starts begun and cut short: refused, never started again.
    const std::string d = install_new();
    CHECK(platform::durable_replace(root + "/cores/" + d + "/tried", "tried 3\n", 8).ok());
    CHECK_OK(launch("good", ended));
    CHECK(has(d, "refused") && !has(d, "good") && link("fallback") == d0);
    CHECK(text(root + "/cores/" + d + "/refused").find("cut short 3 times") != std::string::npos);

    // A build that cannot be started at all: refused, the fallback started.
    const std::string path = builds + "/not-a-program";
    std::ofstream(path, std::ios::binary) << "not a program\n";
    std::string e;
    CHECK_OK(boot::install(root, path, e));
#if !defined(_WIN32)
    fs::permissions(root + "/cores/" + e + "/core", fs::perms::owner_all);
#endif
    CHECK_OK(launch("good", ended));
    CHECK(has(e, "refused") && link("fallback") == d0);

    // A good new build replaces the fallback.
    const std::string f = install_new();
    CHECK_OK(launch("good", ended));
    CHECK(has(f, "good") && link("fallback") == f);
}

class Stopper : public boot::Observer {
public:
    std::vector<boot::Step> steps;
    void seen(boot::Step step, const std::string&, const char*) override { steps.push_back(step); }
};

void deaths() {
    std::printf("-- the launcher dies part way\n");
    platform::ExitStatus ended;
    std::string before = link("fallback");
    // Dies right after starting a new build's first start: the build is killed with it, and its first start begun
    // again next time (a launcher's death is not the build's fault), where it marks itself good.
    const std::string g = install_new();
    Stopper stop;
    stop.stop_after = 2;
    CHECK(boot_core::set_plan(root, "hang"));
    platform::Status s = boot::launch(root, clock_, options, ended, &stop);
    CHECK(!s.ok() && s.what.find("stopped after step") != std::string::npos);
    CHECK(stop.steps.size() == 2 && stop.steps[0] == boot::Step::start && stop.steps[1] == boot::Step::spawnfirst);
    CHECK(has(g, "tried") && !has(g, "refused"));
    CHECK_OK(launch("good", ended));
    CHECK(has(g, "good") && !has(g, "refused") && link("fallback") == g);
    before = g;

    // Dies between a good build's mark and its promotion: the next start promotes it.
    const std::string h = install_new();
    Stopper seen;
    seen.stop_after = 3;  // start, spawnfirst, then seen or ended
    CHECK(boot_core::set_plan(root, "good"));
    s = boot::launch(root, clock_, options, ended, &seen);
    CHECK(!s.ok() && has(h, "good") && link("fallback") == before);
    CHECK_OK(launch("good", ended));
    CHECK(link("fallback") == h);
}

void refusals() {
    std::printf("-- launch refusals\n");
    platform::ExitStatus ended;
    {
        platform::Lock other;
        CHECK_OK(platform::Lock::try_acquire(root + "/boot.lock", other));
        CHECK_REFUSED(launch("good", ended), Code::busy);
    }
    // `current` names no build: the fallback is started.
    const std::string good = link("fallback");
    CHECK(platform::durable_replace(root + "/current", "garbage\n", 8).ok());
    CHECK_OK(launch("good", ended));
    CHECK(link("fallback") == good);
    // Neither link names a good build: nothing to boot.
    CHECK(platform::durable_replace(root + "/fallback", "0123456789abcdef\n", 17).ok());
    CHECK_REFUSED(launch("good", ended), Code::not_found);
    CHECK(platform::durable_replace(root + "/fallback", (good + "\n").data(), 17).ok());
    CHECK_REFUSED(boot::launch(fs::absolute("no-such-root").string(), clock_, options, ended), Code::not_found);
    boot::LaunchOptions bad_poll = options;
    bad_poll.poll_ms = 0;
    CHECK_REFUSED(boot::launch(root, clock_, bad_poll, ended), Code::invalid);
    boot::LaunchOptions bad_deadline = options;
    bad_deadline.deadline_ms = -1;
    CHECK_REFUSED(boot::launch(root, clock_, bad_deadline, ended), Code::invalid);
#if defined(_WIN32)
    HANDLE saved_out = GetStdHandle(STD_OUTPUT_HANDLE);
    SetStdHandle(STD_OUTPUT_HANDLE, nullptr);
    platform::Status no_console = launch("good", ended);
    SetStdHandle(STD_OUTPUT_HANDLE, saved_out);
    CHECK_OK(no_console);
#endif
}

// A fake clock for the stop waits: each sleep moves it step ms (0: it never moves) and is counted. No real time passes.
class CountingClock : public boot::Clock {
public:
    explicit CountingClock(std::int64_t step) : step_(step) {}
    int sleeps = 0;
    std::int64_t now_ms() override { return now_; }
    void sleep_ms(int) override { ++sleeps; now_ += step_; }
private:
    std::int64_t step_;
    std::int64_t now_ = 1000;
};

// Asks the launcher to stop as soon as the first start is spawned: the next thing it does is its graceful stop.
class StopAtSpawn : public boot::Observer {
public:
    bool saw_termstop = false;
    void seen(boot::Step step, const std::string&, const char*) override {
        if (step == boot::Step::spawnfirst) boot::request_stop();
        if (step == boot::Step::termstop) saw_termstop = true;
    }
};

// A graceful stop waits kCoreEndMs of the launcher's clock for the build to end (boot/ordered_stop.h), not a count of
// sleeps: under a clock whose 10 ms sleep lasts a 16 ms Windows timer tick it gives up after fewer sleeps. A clock that
// never moves still ends, at a try for each 10 ms. The build here ignores its lifeline, so each stop waits its
// whole time and then kills it.
void stop_waits() {
    std::printf("-- stop waits\n");
    platform::ExitStatus ended;
    const std::string id = install_new();
    CHECK(boot_core::set_plan(root, "deaf"));
    CountingClock tick(16), frozen(0);
    StopAtSpawn tick_stop, frozen_stop;
    CHECK_OK(boot::launch(root, tick, options, ended, &tick_stop));
    boot::clear_stop_signal();
    CHECK(tick_stop.saw_termstop);
    CHECK(tick.sleeps == boot::kCoreEndMs / 16);
    CHECK_OK(boot::launch(root, frozen, options, ended, &frozen_stop));
    boot::clear_stop_signal();
    CHECK(frozen_stop.saw_termstop);
    CHECK(frozen.sleeps == boot::kCoreEndMs / 10);
    CHECK(!has(id, "refused") && !has(id, "good"));
}

// The main application link has closed by now. Only the separate status pair is still open.
void login_save_channel() {
    platform::Handle parent, child;
    CHECK_OK(platform::local_pair(parent, child));
    boot::LoginSaveNotice notice;
    CHECK(notice.read(parent) == 0 && !notice.heard());
    boot::LoginSaveNotice::send(child, 50001);
    CHECK(notice.read(parent) == 0 && !notice.heard());
    {
        platform::Handle reader, writer;
        CHECK_OK(platform::local_pair(reader, writer));
        boot::LoginSaveNotice nothing;
        boot::LoginSaveNotice::send(writer, 0);
        CHECK(nothing.read(reader) == 0 && nothing.heard());
    }
    boot::LoginSaveNotice::send(child, 17500);
    CHECK(notice.read(parent) == 17500);
    boot::LoginSaveNotice::send(child, 50000);
    CHECK(notice.read(parent) == 17500);  // no second allowance
    platform::Handle other, noisy;
    CHECK_OK(platform::local_pair(other, noisy));
    constexpr char line[] = "SAVING_LOGIN 50000\n";
    CHECK_OK(platform::write_all(noisy, line, sizeof line - 1));
    boot::LoginSaveNotice noise;
    CHECK(noise.read(other) == 0 && !noise.heard());
    // A split control frame is not a notice until complete. A claimed 50,001 ms is outside the contract.
    for (const auto low : {0x50, 0x51}) {
        platform::Handle reader, writer;
        CHECK_OK(platform::local_pair(reader, writer));
        const std::uint8_t bytes[] = {0, 'N', 'X', 'L', 'S', 1, 0xc3, static_cast<std::uint8_t>(low)};
        boot::LoginSaveNotice split;
        CHECK_OK(platform::write_all(writer, bytes, sizeof bytes - 1));
        CHECK(split.read(reader) == 0);
        CHECK_OK(platform::write_all(writer, bytes + sizeof bytes - 1, 1));
        CHECK(split.read(reader) == (low == 0x50 ? 50000u : 0u));
    }
}

// The lifeline: a launcher that dies (here killed, its group with it) takes its build with it, though the build
// leads a group of its own: the build's input ends and it exits (Windows: the launcher's job holds the build's).
void lifeline(const std::string& self) {
    std::printf("-- lifeline\n");
    const std::string id = install_new();
    CHECK(boot_core::set_plan(root, "hold"));
    platform::SpawnOptions o;
    o.argv = {self, "launcher", root};
    for (int n : {1, 2}) {
        if (platform::standard_handle(n) != platform::invalid_handle) o.handles.push_back({n, platform::standard_handle(n)});
    }
    platform::Process launcher;
    CHECK_OK(platform::Process::spawn(o, launcher));
    auto wait_for = [](bool want_held) {
        for (int i = 0; i < 2000; ++i) {  // 20 s at most
            platform::Lock probe;
            platform::Status s = platform::Lock::try_acquire(root + "/held.lock", probe);
            if (s.ok() != want_held) return true;
            std::this_thread::sleep_for(std::chrono::milliseconds(10));
        }
        return false;
    };
    CHECK(wait_for(true));  // the build holds its lock
    CHECK_OK(launcher.kill_group());
    platform::ExitStatus status;
    CHECK_OK(launcher.wait(status));
    CHECK(wait_for(false));  // and lets it go: the build has ended
    CHECK(has(id, "tried") && !has(id, "good"));
}

}  // namespace

int main(int argc, char** argv) {
    int core = boot_core::run(argc, argv);
    if (core >= 0) return core;
    if (argc == 3 && std::string(argv[1]) == "launcher") {
        platform::ExitStatus ended;
        return boot::launch(argv[2], boot::system_clock(), boot::LaunchOptions{}, ended).ok() ? 0 : 1;
    }
    root = fs::absolute("root").string();
    builds = fs::absolute("builds").string();
    fs::remove_all(root);
    fs::remove_all(builds);
    fs::create_directories(builds);
    options.deadline_ms = 200;
    options.poll_ms = 10;
    std::string self;
    CHECK_OK(platform::self_path(self));
    first_starts();
    deaths();
    refusals();
    stop_waits();
    login_save_channel();
    lifeline(self);
    return check::finish("core_launch_test");
}

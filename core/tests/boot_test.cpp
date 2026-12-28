// Unit tests of layer 2's files (core/boot): install, install_boot, mark_good, the two service files and the verbs,
// every refusal, on a real directory tree in the test's own working directory. No process is started
// (launch_test.cpp starts builds). The held judge.lock case launches a build that cannot start: once on the real
// clock, whose wait it pays (50 ms), and on fake clocks (CountingClock) that pass no real time.
#include <filesystem>
#include <fstream>

#include "boot/boot.h"
#include "boot/login_save_notice.h"
#include "boot/ordered_stop.h"
#include "check.h"

#if !defined(_WIN32)
#include <sys/stat.h>
#include <unistd.h>
#else
#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>
#endif

using namespace nexus::core;
using platform::Code;
namespace fs = std::filesystem;

namespace {

#if defined(_WIN32)
const char* const exe = "core.exe";
#else
const char* const exe = "core";
#endif

std::string text(const std::string& path) {
    std::string out;
    if (!platform::read_file(path, 1 << 20, out).ok()) out.clear();
    return out;
}

void write(const std::string& path, const std::string& bytes) { std::ofstream(path, std::ios::binary) << bytes; }

class Stopper : public boot::Observer {
public:
    std::vector<boot::Step> steps;
    void seen(boot::Step step, const std::string&, const char*) override { steps.push_back(step); }
};

// A fake clock: each sleep moves it step ms (0: it never moves) and is counted. No real time passes.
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

void installs(const std::string& root) {
    std::printf("-- installs\n");
    write("build-a", "build a");
    write("build-b", "build b");
    std::string a, b, again;
    CHECK_OK(boot::install(root, "build-a", a));  // the root is made
    CHECK(a.size() == 16 && a.find_first_not_of("0123456789abcdef") == std::string::npos);
    CHECK(text(root + "/current") == a + "\n");
    CHECK(text(root + "/cores/" + a + "/" + exe) == "build a");
    CHECK(!fs::exists(root + "/fallback"));  // only a launcher writes it
#if !defined(_WIN32)
    struct stat st;
    CHECK(::stat((root + "/cores/" + a + "/" + exe).c_str(), &st) == 0 && (st.st_mode & 0777) == 0700);
#endif
    CHECK_REFUSED(boot::install(root, "build-a", again), Code::exists);  // current already
    CHECK(again == a);
    CHECK_OK(boot::install(root, "build-b", b));
    CHECK(b != a && text(root + "/current") == b + "\n");
    // An older build, placed already: kept as it is, and current again (a rollback by hand).
    write(root + "/cores/" + a + "/good", "good\n");
    CHECK_OK(boot::install(root, "build-a", again));
    CHECK(again == a && text(root + "/current") == a + "\n" && text(root + "/cores/" + a + "/" + exe) == "build a");

    // Stopped after placing, as an install that died there: placed, `current` unchanged.
    write("build-c", "build c");
    Stopper stop;
    stop.stop_after = 1;
    std::string c;
    platform::Status s = boot::install(root, "build-c", c, &stop);
    CHECK(!s.ok() && s.what.find("stopped after step") != std::string::npos);
    CHECK(stop.steps.size() == 1 && stop.steps[0] == boot::Step::place);
    CHECK(fs::exists(root + "/cores/" + c + "/" + exe) && text(root + "/current") == a + "\n");
    Stopper whole;
    CHECK_OK(boot::install(root, "build-c", c, &whole));
    CHECK(whole.steps.size() == 2 && whole.steps[1] == boot::Step::link && text(root + "/current") == c + "\n");
}

void install_refusals(const std::string& root) {
    std::printf("-- install refusals\n");
    std::string id;
    CHECK_REFUSED(boot::install(root, "no-such-build", id), Code::not_found);
    fs::create_directories("a-directory");
    CHECK_REFUSED(boot::install(root, "a-directory", id), Code::invalid);
    CHECK_REFUSED(boot::install("no-such-parent/root", "build-a", id), Code::not_found);
    // A build refused before.
    write("build-d", "build d");
    CHECK_OK(boot::install(root, "build-d", id));
    write(root + "/cores/" + id + "/refused", "it ended before its mark\n");
    CHECK_OK(boot::install(root, "build-a", id));
    CHECK_REFUSED(boot::install(root, "build-d", id), Code::invalid);
    // Another install holds the lock.
    {
        platform::Lock other;
        CHECK_OK(platform::Lock::try_acquire(root + "/install.lock", other));
        CHECK_REFUSED(boot::install(root, "build-b", id), Code::busy);
    }
    CHECK_OK(boot::install(root, "build-b", id));
    // Empty executable refused.
    { std::ofstream("empty-build", std::ios::binary); }
    CHECK_REFUSED(boot::install(root, "empty-build", id), Code::invalid);
    CHECK_REFUSED(boot::install_boot(root, "empty-build"), Code::invalid);
    // install_boot also respects install.lock.
    {
        platform::Lock other;
        CHECK_OK(platform::Lock::try_acquire(root + "/install.lock", other));
        CHECK_REFUSED(boot::install_boot(root, "build-a"), Code::busy);
    }
    // Past 256 MiB.
    { std::ofstream("huge", std::ios::binary); }
    fs::resize_file("huge", (std::uintmax_t(256) << 20) + 1);
    CHECK_REFUSED(boot::install(root, "huge", id), Code::too_long);
    CHECK_REFUSED(boot::install_boot(root, "huge"), Code::too_long);
    fs::remove("huge");
}

void launcher_and_marks(const std::string& root) {
    std::printf("-- install_boot, mark_good\n");
#if defined(_WIN32)
    const std::string boot_file = root + "/boot.exe";
#else
    const std::string boot_file = root + "/boot";
#endif
    CHECK_OK(boot::install_boot(root, "build-a"));
    CHECK(text(boot_file) == "build a");
    CHECK_REFUSED(boot::install_boot(root, "no-such-build"), Code::not_found);
    CHECK_REFUSED(boot::install_boot("no-such-parent/root", "build-a"), Code::not_found);

    const std::string b = text(root + "/current").substr(0, 16);  // build b, installed last
    CHECK_OK(boot::mark_good(root, b));
    CHECK(text(root + "/cores/" + b + "/good") == "good\n");
    CHECK_REFUSED(boot::mark_good(root, "not-an-id"), Code::invalid);
    CHECK_REFUSED(boot::mark_good(root, "0123456789ABCDEF"), Code::invalid);
    CHECK_REFUSED(boot::mark_good(root, "0123456789abcdef"), Code::not_found);
    std::string d;
    write("build-e", "build e");
    CHECK_OK(boot::install(root, "build-e", d));
    write(root + "/cores/" + d + "/refused", "no mark within 60000 ms\n");
    CHECK_REFUSED(boot::mark_good(root, d), Code::invalid);
    CHECK(!fs::exists(root + "/cores/" + d + "/good"));
}

void service_files() {
    std::printf("-- service files\n");
    std::string out;
    CHECK_OK(boot::service_text(boot::Service::launchd, "/Users/a b/.nexus/core/boot", "/Users/a b/.nexus/core", out));
    CHECK(out.find("<string>com.robotgamedevelopers.nexus-core</string>") != std::string::npos);
    CHECK(out.find("<string>/Users/a b/.nexus/core/boot</string>\n\t\t<string>boot</string>\n\t\t<string>/Users/a b/.nexus/core</string>") !=
          std::string::npos);
    CHECK(out.find("<key>KeepAlive</key>\n\t<true/>") != std::string::npos);
    CHECK(out.find("<key>ExitTimeOut</key>\n\t<integer>72</integer>") != std::string::npos);
    CHECK_OK(boot::service_text(boot::Service::launchd, "/x/&<>\"'", "/r", out));
    CHECK(out.find("<string>/x/&amp;&lt;&gt;&quot;&apos;</string>") != std::string::npos);

    CHECK_OK(boot::service_text(boot::Service::systemd, "/home/a b/boot", "/home/a b/core", out));
    CHECK(out.find("ExecStart=\"/home/a b/boot\" boot \"/home/a b/core\"\n") != std::string::npos);
    // systemd signals the launcher alone. Nexus closes its child connections and handles their stop deadlines.
    CHECK(out.find("KillMode=process\n") != std::string::npos);
    CHECK(out.find("TimeoutStopSec=72\n") != std::string::npos);
    CHECK(out.find("Restart=always\n") != std::string::npos && out.find("StartLimitIntervalSec=0\n") != std::string::npos);
    CHECK_OK(boot::service_text(boot::Service::systemd, "/x/%h$HOME\\\"", "/r", out));
    CHECK(out.find("ExecStart=\"/x/%%h$$HOME\\\\\\\"\" boot \"/r\"") != std::string::npos);

    for (boot::Service kind : {boot::Service::launchd, boot::Service::systemd}) {
        CHECK_REFUSED(boot::service_text(kind, "relative/boot", "/r", out), Code::invalid);
        CHECK_REFUSED(boot::service_text(kind, "/b", "", out), Code::invalid);
        CHECK_REFUSED(boot::service_text(kind, "/b\nExecStartPre=/bin/evil", "/r", out), Code::invalid);
        CHECK_REFUSED(boot::service_text(kind, "/b", std::string("/r\x7f", 3), out), Code::invalid);
        CHECK_REFUSED(boot::service_text(kind, "/r/apps/0123456789abcdef/Nexus", "/r", out), Code::invalid);
        CHECK_REFUSED(boot::service_text(kind, "/r/cores/0123456789abcdef/core", "/r", out), Code::invalid);
    }
}

void verbs(const std::string& root) {
    std::printf("-- verbs\n");
    CHECK(boot::verb({}) == 2);
    CHECK(boot::verb({"install", root}) == 2);
    CHECK(boot::verb({"service", "upstart", "unit", "/b", "/r"}) == 2);
    write("build-f", "build f");
    CHECK(boot::verb({"install", root, "build-f"}) == 0);
    CHECK(boot::verb({"install", root, "build-f"}) == 1);  // current already
    CHECK(boot::verb({"install-boot", root, "build-f"}) == 0);
    CHECK(boot::verb({"mark-good", root, "nope"}) == 1);
    CHECK(boot::verb({"mark-good", root, text(root + "/current").substr(0, 16)}) == 0);
    CHECK(boot::verb({"service", "systemd", "nexus-core.service", "/b", "/r"}) == 0);
    CHECK(text("nexus-core.service").find("ExecStart=\"/b\" boot \"/r\"") != std::string::npos);
    CHECK(boot::verb({"service", "launchd", "core.plist", "relative", "/r"}) == 1);
    CHECK(!fs::exists("core.plist"));
}

void login_save_stop() {
    constexpr std::int64_t start = 777;
    for (const auto left : {0, 1000, 8000, 17500, 50000}) {
        const auto limit = left <= 8000 ? 10000 : left + 2000;
        boot::OrderedStop stop(start);
        CHECK(!stop.due(start + 1999, false, false, left).window);
        CHECK(stop.due(start + 2000, false, false, left).window);
        CHECK(!stop.due(start + limit - 1, false, false, left).server);
        const auto due = stop.due(start + limit, false, false, left);
        CHECK(due.server && !due.window);
        CHECK(!stop.due(start + 60000, false, false, left).server);
        boot::OrderedStop ended(start);
        CHECK(!ended.due(start + limit, true, true, left).server);
    }
    platform::Handle parent, child;
    CHECK_OK(platform::local_pair(parent, child));
    boot::LoginSaveNotice notice;
    CHECK(notice.read(parent) == 0);
    boot::LoginSaveNotice::send(child, 1000);
    CHECK(notice.read(parent) == 0);
    boot::LoginSaveNotice::send(child, 17500);
    CHECK(notice.read(parent) == 17500);
    boot::LoginSaveNotice::send(child, 50000);
    CHECK(notice.read(parent) == 17500);  // no second allowance
    platform::Handle other, noisy;
    CHECK_OK(platform::local_pair(other, noisy));
    constexpr char line[] = "SAVING_LOGIN 50000\n";
    CHECK_OK(platform::write_all(noisy, line, sizeof line - 1));
    boot::LoginSaveNotice noise;
    CHECK(noise.read(other) == 0);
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

}  // namespace

int main() {
    login_save_stop();
    const std::string root = fs::absolute("root").string();
    fs::remove_all(root);
    fs::remove_all("no-such-parent");
    installs(root);
    install_refusals(root);
    launcher_and_marks(root);
    service_files();
    verbs(root);
    // Regression: an OS/read error probing `good` must not masquerade as `not_found` and write `refused`.
    {
        std::printf("-- good marker read error does not write refused\n");
        write("build-unreadable", "build unreadable");
        std::string gid;
        CHECK_OK(boot::install(root, "build-unreadable", gid));
        write(root + "/cores/" + gid + "/tried", "tried\n");
        const std::string good_path = root + "/cores/" + gid + "/good";
        write(good_path, "good\n");
        platform::ExitStatus ended;
#if !defined(_WIN32)
        if (::geteuid() != 0) {
            fs::permissions(good_path, fs::perms::none);
            CHECK_REFUSED(boot::launch(root, boot::system_clock(), boot::LaunchOptions{}, ended), Code::os);
            CHECK(!fs::exists(root + "/cores/" + gid + "/refused"));
            fs::permissions(good_path, fs::perms::owner_read | fs::perms::owner_write);
        }
#else
        HANDLE hold = CreateFileW(fs::path(good_path).c_str(), GENERIC_READ, 0, nullptr, OPEN_EXISTING,
                                  FILE_ATTRIBUTE_NORMAL, nullptr);
        CHECK(hold != INVALID_HANDLE_VALUE);
        CHECK_REFUSED(boot::launch(root, boot::system_clock(), boot::LaunchOptions{}, ended), Code::busy);
        CHECK(!fs::exists(root + "/cores/" + gid + "/refused"));
        CloseHandle(hold);
#endif
        // Also verify non-not_found directory error on `good` never writes `refused` (even if running as root).
        write("build-dir-good", "build dir good");
        std::string did;
        CHECK_OK(boot::install(root, "build-dir-good", did));
        write(root + "/cores/" + did + "/tried", "tried\n");
        fs::create_directory(root + "/cores/" + did + "/good");
        CHECK_REFUSED(boot::launch(root, boot::system_clock(), boot::LaunchOptions{}, ended), Code::invalid);
        CHECK(!fs::exists(root + "/cores/" + did + "/refused"));
    }

    // Slice 1 Aurora hardening (Instrument 12):
    // 1) boot::install refuses silent byte mismatch if cores/<id>/core was tampered on disk;
    // 2) boot::launch checks judge.lock acquisition and refuses when judge.lock is held externally;
    // 3) platform::read_file_tail preserves newest tail bytes.
    {
        std::printf("-- slice1 tampered placed build, held judge.lock, and read_file_tail\n");
        write("build-slice1-tamper", "authentic-core-binary-bytes");
        std::string tid;
        CHECK_OK(boot::install(root, "build-slice1-tamper", tid));
        // Tamper placed binary in-place to differ from source while matching id directory:
        write(root + "/cores/" + tid + "/" + exe, "CORRUPTED-core-binary-bytes");
        std::string tid2;
        CHECK_REFUSED(boot::install(root, "build-slice1-tamper", tid2), Code::invalid);
        // Restore authentic bytes and test held judge.lock refusal in boot::launch:
        write(root + "/cores/" + tid + "/" + exe, "authentic-core-binary-bytes");
        {
            platform::Lock jlock;
            CHECK_OK(platform::Lock::try_acquire(root + "/cores/" + tid + "/judge.lock", jlock));
            platform::ExitStatus ended{};
            CHECK_REFUSED(boot::launch(root, boot::system_clock(), boot::LaunchOptions{}, ended), Code::busy);
            CHECK(!fs::exists(root + "/cores/" + tid + "/refused"));
            // The held judge.lock is waited on for 50 ms of the clock, not for 50 counted sleeps: under a clock whose
            // 1 ms sleep lasts a 16 ms Windows timer tick it is busy after at most 4 sleeps (counted, it took 50,
            // about 0.75 s). A clock that never moves still ends, at the 50 tries.
            CountingClock tick(16), frozen(0);
            CHECK_REFUSED(boot::launch(root, tick, boot::LaunchOptions{}, ended), Code::busy);
            CHECK(tick.sleeps >= 1 && tick.sleeps <= 4);
            CHECK_REFUSED(boot::launch(root, frozen, boot::LaunchOptions{}, ended), Code::busy);
            CHECK(frozen.sleeps == 50);
            CHECK(!fs::exists(root + "/cores/" + tid + "/refused"));
        }

        const std::string tail_file = root + "/tail-check.log";
        write(tail_file, "OLD_PREFIX_000000000000000000000000_NEWEST_TAIL_16B!");
        std::string tail_out;
        CHECK_OK(platform::read_file_tail(tail_file, 16, tail_out));
        CHECK(tail_out == "NEWEST_TAIL_16B!");
    }
    return check::finish("core_boot_test");
}

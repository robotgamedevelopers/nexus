// Unit tests of layer 2's files (core/boot): install, install_boot, mark_good, the two service files and the verbs,
// every refusal, on a real directory tree in the test's own working directory. No process is started and no clock
// is read (launch_test.cpp starts builds).
#include <filesystem>
#include <fstream>

#include "boot/boot.h"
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
    CHECK_OK(boot::service_text(boot::Service::launchd, "/x/&<>\"'", "/r", out));
    CHECK(out.find("<string>/x/&amp;&lt;&gt;&quot;&apos;</string>") != std::string::npos);

    CHECK_OK(boot::service_text(boot::Service::systemd, "/home/a b/boot", "/home/a b/core", out));
    CHECK(out.find("ExecStart=\"/home/a b/boot\" boot \"/home/a b/core\"\n") != std::string::npos);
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

}  // namespace

int main() {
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
        }

        const std::string tail_file = root + "/tail-check.log";
        write(tail_file, "OLD_PREFIX_000000000000000000000000_NEWEST_TAIL_16B!");
        std::string tail_out;
        CHECK_OK(platform::read_file_tail(tail_file, 16, tail_out));
        CHECK(tail_out == "NEWEST_TAIL_16B!");
    }
    // Hardening regressions: first_starts overflow/traversal, symlinked cores/<id>, and boot verb lock/root refusal.
    {
        std::printf("-- first_starts bounds, install dir-symlink escape, and boot verb lock\n");
        // 1) first_starts rejects invalid build ids (no path traversal) and clamps integer overflows without UB.
        fs::create_directories(root + "/outside_traversal");
        write(root + "/outside_traversal/tried", "tried 2\n");
        CHECK(boot::first_starts(root, "../outside_traversal") == 0);
        CHECK(boot::first_starts(root, "not-a-valid-id") == 0);

        write("build-tried-ovf", "build-tried-ovf");
        std::string oid;
        CHECK_OK(boot::install(root, "build-tried-ovf", oid));
        write(root + "/cores/" + oid + "/tried", "tried 2147483648\n");
        CHECK(boot::first_starts(root, oid) >= 3);
        write(root + "/cores/" + oid + "/tried", "tried 99999999999999999999\n");
        CHECK(boot::first_starts(root, oid) >= 3);
        write(root + "/cores/" + oid + "/tried", "tried -5\n");
        CHECK(boot::first_starts(root, oid) == 1);
        write(root + "/cores/" + oid + "/tried", "tried 2\n");
        CHECK(boot::first_starts(root, oid) == 2);

#if !defined(_WIN32)
        // 2) install() refuses symlinked <root>/cores/<id> and <root>/cores even when <exe_path> exists and matches bytes.
        {
            const std::string sym_root = root + "_sym_escape";
            fs::remove_all(sym_root);
            fs::create_directories(sym_root + "/cores");
            write("build-sym-target", "sym-target-binary-bytes");
            // Compute content id via an isolated temporary root first.
            std::string sid;
            const std::string id_probe_root = root + "_sym_probe";
            fs::remove_all(id_probe_root);
            CHECK_OK(boot::install(id_probe_root, "build-sym-target", sid));

            const std::string ext_dir = root + "_ext_build_dir";
            fs::remove_all(ext_dir);
            fs::create_directories(ext_dir);
            write(ext_dir + "/" + exe, "sym-target-binary-bytes");
            CHECK(::symlink(ext_dir.c_str(), (sym_root + "/cores/" + sid).c_str()) == 0);

            std::string sid2;
            CHECK_REFUSED(boot::install(sym_root, "build-sym-target", sid2), Code::exists);
            CHECK(!fs::exists(sym_root + "/current"));

            // Also refuse symlinked <root>/cores itself when matching <id>/<exe> already exists inside target.
            const std::string sym_cores_root = root + "_sym_cores_escape";
            fs::remove_all(sym_cores_root);
            fs::create_directories(sym_cores_root);
            const std::string ext_cores = root + "_ext_cores_dir";
            fs::remove_all(ext_cores);
            fs::create_directories(ext_cores + "/" + sid);
            write(ext_cores + "/" + sid + "/" + exe, "sym-target-binary-bytes");
            CHECK(::symlink(ext_cores.c_str(), (sym_cores_root + "/cores").c_str()) == 0);

            std::string sid3;
            CHECK_REFUSED(boot::install(sym_cores_root, "build-sym-target", sid3), Code::exists);
            CHECK(!fs::exists(sym_cores_root + "/current"));

            fs::remove_all(sym_root);
            fs::remove_all(id_probe_root);
            fs::remove_all(ext_dir);
            fs::remove_all(sym_cores_root);
            fs::remove_all(ext_cores);
        }

        // 3) boot::verb("boot", ...) refuses held service.lock, symlinked service.lock, and symlinked root.
        {
            const std::string bverb_root = root + "_bverb";
            fs::remove_all(bverb_root);
            fs::create_directories(bverb_root);
            {
                platform::Lock slock;
                CHECK_OK(platform::Lock::try_acquire(bverb_root + "/service.lock", slock));
                CHECK(boot::verb({"boot", bverb_root}) == 1);
            }
            fs::remove(bverb_root + "/service.lock");
            write(bverb_root + "/decoy", "x");
            CHECK(::symlink((bverb_root + "/decoy").c_str(), (bverb_root + "/service.lock").c_str()) == 0);
            CHECK(boot::verb({"boot", bverb_root}) == 1);

            const std::string bverb_sym_root = root + "_bverb_sym";
            fs::remove_all(bverb_sym_root);
            CHECK(::symlink(bverb_root.c_str(), bverb_sym_root.c_str()) == 0);
            CHECK(boot::verb({"boot", bverb_sym_root}) == 1);
            fs::remove_all(bverb_sym_root);
            fs::remove_all(bverb_root);
        }
#endif
    }
    return check::finish("core_boot_test");
}

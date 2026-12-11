#include "app/engine/reserve_cli.h"

#include <cstdio>
#include <cstdlib>
#include <filesystem>
#if !defined(_WIN32)
#include <fcntl.h>
#include <sys/stat.h>
#endif
#include <fstream>
#include <string>
#include <vector>
#if defined(_WIN32)
#include <windows.h>
#else
#include <unistd.h>
#endif

namespace {

int g_failures = 0;

void check_cond(bool cond, const char* expr, int line) {
    if (!cond) {
        std::fprintf(stderr, "FAIL line %d: %s\n", line, expr);
        ++g_failures;
    }
}

#define CHECK(x) check_cond((x), #x, __LINE__)

std::string extract_field(const std::string& line, const std::string& key) {
    const std::string needle = key + "=";
    const std::size_t pos = line.find(needle);
    if (pos == std::string::npos) return {};
    const std::size_t start = pos + needle.size();
    std::size_t end = line.find_first_of(" \n", start);
    if (end == std::string::npos) end = line.size();
    return line.substr(start, end - start);
}

}  // namespace

int main() {
    using namespace nexus::app::engine;
    using namespace nexus::app::jobs;

    const std::filesystem::path dir =
        std::filesystem::temp_directory_path() / ("nexus-reserve-cli-test-" + std::to_string(
#if defined(_WIN32)
            static_cast<unsigned long>(::GetCurrentProcessId())
#else
            static_cast<unsigned long>(::getpid())
#endif
        ));
    std::error_code ec;
    std::filesystem::remove_all(dir, ec);
    const std::string state_dir = dir.string();

    ManualClock clock(1700000000);
    std::string out, err;

    // 1. Fail-closed usage errors.
    CHECK(run_reserve_cli({}, state_dir, clock, out, err) == 2);
    CHECK(run_reserve_cli({"bogus"}, state_dir, clock, out, err) == 2);
    CHECK(run_reserve_cli({"status"}, "", clock, out, err) == 2);
    CHECK(run_reserve_cli({"acquire"}, state_dir, clock, out, err) == 2);
    CHECK(run_reserve_cli({"set"}, state_dir, clock, out, err) == 2);

    // 2. Fail closed on `set` without capability grant, then configure capacity=4 with grant.
    struct AllowAdminSetCaps final : nexus::app::jobs::CapabilityChecker {
        bool granted(const std::string& principal, const std::string& capability) const override {
            return principal == "admin" && capability == "reserve.set";
        }
    } caps;
    CHECK(run_reserve_cli({"set", "--slots", "4", "--principal", "admin"}, state_dir, clock, out, err) == 1);
    CHECK(run_reserve_cli({"set", "--slots", "4", "--principal", "guest"}, state_dir, clock, out, err, &caps) == 1);
    CHECK(run_reserve_cli({"set", "--slots", "4", "--principal", "admin"}, state_dir, clock, out, err, &caps) == 0);
    CHECK(out.find("capacity=4") != std::string::npos);

    CHECK(run_reserve_cli({"status"}, state_dir, clock, out, err) == 0);
    CHECK(out.find("capacity=4 available=4") != std::string::npos);

    // 3. Acquire 2 slots for worker-a.
    CHECK(run_reserve_cli({"acquire", "--owner", "worker-a", "--slots", "2", "--minutes", "10"},
                          state_dir, clock, out, err) == 0);
    CHECK(out.find("state=held") != std::string::npos);
    CHECK(out.find("available=2/4") != std::string::npos);
    const std::string tok_a = extract_field(out, "lease");
    CHECK(!tok_a.empty());

    // 3b. status without --owner shows counts/capacity only (no lease tokens or other owners);
    //     status --owner <name> shows only that caller's own lease summary without raw token.
    CHECK(run_reserve_cli({"status"}, state_dir, clock, out, err) == 0);
    CHECK(out.find("capacity=4 available=2 active=1") != std::string::npos);
    CHECK(out.find("token=") == std::string::npos);
    CHECK(out.find(tok_a) == std::string::npos);
    CHECK(out.find("owner=worker-a") == std::string::npos);

    CHECK(run_reserve_cli({"status", "--owner", "worker-a"}, state_dir, clock, out, err) == 0);
    CHECK(out.find("lease owner=worker-a slots=2") != std::string::npos);
    CHECK(out.find("token=") == std::string::npos);
    CHECK(out.find(tok_a) == std::string::npos);

    CHECK(run_reserve_cli({"status", "--owner", "worker-b"}, state_dir, clock, out, err) == 0);
    CHECK(out.find("capacity=4 available=2 active=1") != std::string::npos);
    CHECK(out.find("worker-a") == std::string::npos);
    CHECK(out.find(tok_a) == std::string::npos);

    // 3c. reserve-audit.jsonl must never contain raw lease tokens.
    {
        std::ifstream af(state_dir + "/reserve-audit.jsonl");
        std::string audit_contents((std::istreambuf_iterator<char>(af)), std::istreambuf_iterator<char>());
        CHECK(!audit_contents.empty());
        CHECK(audit_contents.find(tok_a) == std::string::npos);
        CHECK(audit_contents.find("[redacted-lease]") != std::string::npos);
    }

    // 4. Contended acquire (3 slots when only 2 available) returns exit 75 (kReserveNoSlotExit).
    CHECK(run_reserve_cli({"acquire", "--owner", "worker-b", "--slots", "3", "--minutes", "10"},
                          state_dir, clock, out, err) == kReserveNoSlotExit);
    CHECK(out.find("state=busy") != std::string::npos);

    // 5. Renew worker-a after advancing clock by 300s.
    clock.advance(300);
    CHECK(run_reserve_cli({"renew", "--owner", "worker-a", "--lease", tok_a, "--minutes", "15"},
                          state_dir, clock, out, err) == 0);
    CHECK(out.find("state=held") != std::string::npos);
    CHECK(out.find("expires=1700001200") != std::string::npos);

    // 6. Release worker-a -> worker-b can now acquire 3 slots.
    CHECK(run_reserve_cli({"release", "--owner", "worker-a", "--lease", tok_a},
                          state_dir, clock, out, err) == 0);
    CHECK(out.find("state=released") != std::string::npos);
    CHECK(out.find("available=4/4") != std::string::npos);

    CHECK(run_reserve_cli({"acquire", "--owner", "worker-b", "--slots", "3", "--minutes", "5"},
                          state_dir, clock, out, err) == 0);
    CHECK(out.find("state=held") != std::string::npos);
    CHECK(out.find("available=1/4") != std::string::npos);

    // 7. Advance clock past expiry -> slots automatically reclaimed.
    clock.advance(600);
    CHECK(run_reserve_cli({"status"}, state_dir, clock, out, err) == 0);
    CHECK(out.find("capacity=4 available=4") != std::string::npos);

#if !defined(_WIN32)
    // 8. StateDirOwnerReserveCaps refuses group/world-accessible (0755) state dir and accepts 0700 owned dir.
    {
        const std::string perm_dir = (dir / "perm_state").string();
        std::filesystem::create_directories(perm_dir, ec);
        CHECK(::chmod(perm_dir.c_str(), 0755) == 0);
        CHECK(run_reserve_cli({"set", "--slots", "8", "--principal", "operator"},
                              perm_dir, clock, out, err, nullptr, true) != 0);
        CHECK(::chmod(perm_dir.c_str(), 0700) == 0);
        CHECK(run_reserve_cli({"set", "--slots", "8", "--principal", "operator"},
                              perm_dir, clock, out, err, nullptr, true) == 0);
        CHECK(out.find("capacity=8") != std::string::npos);
    }

    // 9. Regression: argv-smuggling attack (--principal --state-dir --job) must be REFUSED when real --state-dir is 0755.
    {
        const std::string shared_dir = (dir / "shared_0755").string();
        std::filesystem::create_directories(shared_dir, ec);
        CHECK(::chmod(shared_dir.c_str(), 0755) == 0);
        const int rc = run_reserve_cli(
            {"set", "--slots", "64", "--state-dir", shared_dir, "--principal", "--state-dir", "--job"},
            "", clock, out, err, nullptr, true);
        CHECK(rc != 0);
        CHECK(out.find("capacity=64") == std::string::npos);
    }

    // 10. Regression: creating a brand-new state_dir under umask(0002) creates it 0700 and lets operator reserve set SUCCEED.
    {
        const std::string fresh_dir = (dir / "fresh_umask0002").string();
        const mode_t prev_umask = ::umask(0002);
        const int rc = run_reserve_cli(
            {"set", "--slots", "12", "--state-dir", fresh_dir, "--principal", "operator"},
            "", clock, out, err, nullptr, true);
        ::umask(prev_umask);
        CHECK(rc == 0);
        CHECK(out.find("capacity=12") != std::string::npos);
        struct stat st{};
        CHECK(::stat(fresh_dir.c_str(), &st) == 0);
        CHECK((st.st_mode & 0777) == 0700);
    }

    // 11. Regression: symlinked state_dir pointing to a 0700 dir must be REFUSED (O_NOFOLLOW).
    {
        const std::string real_0700 = (dir / "real_0700").string();
        const std::string link_dir = (dir / "link_to_0700").string();
        std::filesystem::create_directories(real_0700, ec);
        CHECK(::chmod(real_0700.c_str(), 0700) == 0);
        CHECK(::symlink(real_0700.c_str(), link_dir.c_str()) == 0);
        const int rc = run_reserve_cli(
            {"set", "--slots", "32", "--state-dir", link_dir, "--principal", "operator"},
            "", clock, out, err, nullptr, true);
        CHECK(rc != 0);
        CHECK(out.find("capacity=32") == std::string::npos);
    }

    // 12. Regression: symlinked store subdir inside a 0700 state_dir must be REFUSED (openat O_NOFOLLOW).
    {
        const std::string outer_0700 = (dir / "outer_0700").string();
        const std::string victim_store = (dir / "victim_store_0755").string();
        std::filesystem::create_directories(outer_0700, ec);
        std::filesystem::create_directories(victim_store, ec);
        CHECK(::chmod(outer_0700.c_str(), 0700) == 0);
        CHECK(::chmod(victim_store.c_str(), 0755) == 0);
        CHECK(::symlink(victim_store.c_str(), (outer_0700 + "/store").c_str()) == 0);
        const int rc = run_reserve_cli(
            {"set", "--slots", "32", "--state-dir", outer_0700, "--principal", "operator"},
            "", clock, out, err, nullptr, true);
        CHECK(rc != 0);
        CHECK(out.find("capacity=32") == std::string::npos);
    }

    // 13. Regression: StateDirOwnerReserveCaps judges the locked store fd + its ".." parent fd directly
    //     (zero path re-resolution): refuses 0755 parent even when store subdir is 0700, accepts 0700/0700.
    {
        const std::string p_dir = (dir / "fd_parent").string();
        const std::string s_dir = p_dir + "/store";
        std::filesystem::create_directories(s_dir, ec);
        CHECK(::chmod(p_dir.c_str(), 0755) == 0);
        CHECK(::chmod(s_dir.c_str(), 0700) == 0);
        const int sfd = ::open(s_dir.c_str(), O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC);
        CHECK(sfd >= 0);
        StateDirOwnerReserveCaps fd_caps(sfd);
        CHECK(!fd_caps.granted("operator", "reserve.set"));
        CHECK(::chmod(p_dir.c_str(), 0700) == 0);
        CHECK(fd_caps.granted("operator", "reserve.set"));
        ::close(sfd);
    }

    // 14. Regression: reserve-audit.jsonl opened via openat(dir_fd, O_NOFOLLOW, 0600):
    //     refuses pre-existing 0644 or symlinked audit file; fresh file is created 0600 with audit record.
    {
        const std::string aud_dir = (dir / "audit_perm_dir").string();
        std::filesystem::create_directories(aud_dir, ec);
        CHECK(::chmod(aud_dir.c_str(), 0700) == 0);
        const std::string aud_path = aud_dir + "/reserve-audit.jsonl";
        {
            std::ofstream f(aud_path);
            f << "preexisting\n";
        }
        CHECK(::chmod(aud_path.c_str(), 0644) == 0);
        CHECK(run_reserve_cli({"set", "--slots", "10", "--state-dir", aud_dir, "--principal", "operator"},
                              "", clock, out, err, nullptr, true) != 0);

        // Symlinked audit file must also be refused.
        CHECK(::unlink(aud_path.c_str()) == 0);
        const std::string outside_file = (dir / "outside_audit.jsonl").string();
        {
            std::ofstream f(outside_file);
            f << "victim\n";
        }
        CHECK(::chmod(outside_file.c_str(), 0600) == 0);
        CHECK(::symlink(outside_file.c_str(), aud_path.c_str()) == 0);
        CHECK(run_reserve_cli({"set", "--slots", "10", "--state-dir", aud_dir, "--principal", "operator"},
                              "", clock, out, err, nullptr, true) != 0);
        {
            std::ifstream vf(outside_file);
            std::string vc((std::istreambuf_iterator<char>(vf)), std::istreambuf_iterator<char>());
            CHECK(vc == "victim\n");
        }

        // Fresh audit file created 0600 and receives audit record.
        CHECK(::unlink(aud_path.c_str()) == 0);
        CHECK(run_reserve_cli({"set", "--slots", "10", "--state-dir", aud_dir, "--principal", "operator"},
                              "", clock, out, err, nullptr, true) == 0);
        struct stat ast{};
        CHECK(::stat(aud_path.c_str(), &ast) == 0);
        CHECK(S_ISREG(ast.st_mode));
        CHECK((ast.st_mode & 0777) == 0600);
        std::ifstream af(aud_path);
        std::string ac((std::istreambuf_iterator<char>(af)), std::istreambuf_iterator<char>());
        CHECK(ac.find("reserve_set") != std::string::npos);
    }
#endif

    std::filesystem::remove_all(dir, ec);
    if (g_failures != 0) {
        std::fprintf(stderr, "app_engine_reserve_cli_test: %d failures\n", g_failures);
        return 1;
    }
    std::printf("PASS app_engine_reserve_cli_test\n");
    return 0;
}

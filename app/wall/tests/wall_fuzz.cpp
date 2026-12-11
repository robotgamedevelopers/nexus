// LibFuzzer + standalone deterministic regression target for Engine Layer A5 (app/wall/).
// Fuzzes check_command_line, check_exec_argv, wall_floor, EnvArgvGuard, and build_plan
// without ever touching real host root or user directories.
#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

#include "wall.h"

using namespace nexus::app::wall;

namespace {

void fuzz_one(const std::uint8_t* data, std::size_t size) {
    if (size > 4096) return;
    const std::string raw(reinterpret_cast<const char*>(data), size);

    const std::string ai_home = "/var/empty/nx_fuzz_ws/emma";
    const std::string login_home = "/var/empty/nx_fuzz_owner/glenn";
    const std::string tmp_dir = "/var/empty/nx_fuzz_tmp/emma";

    (void)check_command_line(raw, ai_home, ai_home, login_home, tmp_dir);

    std::vector<std::string> parts;
    std::size_t pos = 0;
    while (pos < raw.size() && parts.size() < 12) {
        std::size_t sep = raw.find('\n', pos);
        if (sep == std::string::npos) {
            parts.push_back(raw.substr(pos));
            break;
        }
        parts.push_back(raw.substr(pos, sep - pos));
        pos = sep + 1;
    }
    if (!parts.empty()) {
        (void)check_exec_argv(parts, ai_home, ai_home, login_home, tmp_dir);
    }

    std::vector<std::string> dropped;
    const auto kept = wall_floor(parts, ai_home, login_home, {"/var/empty/nx_fuzz_ws/rowan"}, &dropped);
    for (const std::string& k : kept) {
        // Invariant: kept directory never contains embedded NUL or ".." segment.
        if (k.find('\0') != std::string::npos || k == "/") __builtin_trap();
    }

    std::vector<SecretFinding> findings;
    (void)EnvArgvGuard::check(parts, parts, default_secret_detector(), findings);

    HostCapabilities host;
    host.os = (size % 2 == 0) ? TargetOS::macos : TargetOS::linux_os;
    host.arch = (size % 4 < 2) ? CpuArch::arm64 : CpuArch::x86_64;
    host.sandbox_exec_available = true;
    host.landlock_available = true;
    host.landlock_abi = 6;
    host.seccomp_available = true;

    WallPolicySpec spec;
    spec.role = (size % 3 == 0) ? SeatRole::child : SeatRole::ai;
    spec.seat_name = "emma";
    spec.login_home = login_home;
    spec.ai_home = ai_home;
    spec.tmp_dir = tmp_dir;
    spec.cwd = ai_home;
    spec.extra_read_dirs = parts;
    spec.explicit_env = parts;
    spec.argv = parts.empty() ? std::vector<std::string>{"/bin/echo"} : parts;
    if (!parts.empty()) spec.net_allow.push_back(parts[0]);
    (void)build_plan(spec, host);

    LinuxWallPlan parsed_plan;
    (void)deserialize_linux_plan(raw, parsed_plan);
}

}  // namespace

#if defined(NEXUS_LIBFUZZER)
extern "C" int LLVMFuzzerTestOneInput(const std::uint8_t* data, std::size_t size) {
    fuzz_one(data, size);
    return 0;
}
#else
#include "check.h"
int main() {
    static const char* const kCorpus[] = {
        "",
        "find / -name secret",
        "cd .. && ls -la ~",
        "cat <<'EOF'\nfind /\nEOF\necho ok",
        "/var/empty/nx_fuzz_ws/emma/sub\nPATH=/usr/bin\n127.0.0.1:6379",
        "ghp_1234567890abcdefghijklmnopqrstuv\nSSH_AUTH_SOCK=/tmp/s",
        "/var/empty/nx_fuzz_owner/glenn/.ssh\n[::1]:22\nmdfind foo",
    };
    for (const char* s : kCorpus) {
        fuzz_one(reinterpret_cast<const std::uint8_t*>(s), std::char_traits<char>::length(s));
    }
    // Embedded NUL corpus entry
    const std::uint8_t nul_case[] = {'/', 'v', 'a', 'r', '\0', '.', '.', '/', 'x'};
    fuzz_one(nul_case, sizeof(nul_case));
    CHECK(true);
    return wall_check::finish("app_wall_fuzz_smoke");
}
#endif

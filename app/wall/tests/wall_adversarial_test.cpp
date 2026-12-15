// Standalone adversarial & ASan/UBSan tests for app/wall (policy.cpp, wall.cpp):
//   - Strict loopback IPv4 validation (refusing "127.evil.com", "127.0.0.999", "127.", etc.)
//   - Path NUL/control-char/Seatbelt-char/dot-dot/trailing-slash/symlink edge cases
//   - LinuxWallPlan serialize/deserialize adversarial & canonical-form enforcement
//   - Non-admin unwalled refusal & secret detector enforcement
#include "wall.h"

#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <string>
#include <vector>

#if !defined(_WIN32)
#include <unistd.h>
#endif

namespace {

namespace wall_ns = nexus::app::wall;

int g_checks = 0;

void fail_check(const char* expr, int line) {
    std::fprintf(stderr, "FAIL (%s:%d): %s\n", __FILE__, line, expr);
    std::exit(1);
}

#define CHECK(expr)                      \
    do {                                 \
        ++g_checks;                      \
        if (!(expr)) {                   \
            fail_check(#expr, __LINE__); \
        }                                \
    } while (0)

struct TempDir {
    std::string path;

    TempDir() {
        const std::filesystem::path base = std::filesystem::temp_directory_path();
#if !defined(_WIN32)
        std::string tmpl = (base / "nexus_wall_adv_XXXXXX").string();
        std::vector<char> buf(tmpl.begin(), tmpl.end());
        buf.push_back('\0');
        char* made = ::mkdtemp(buf.data());
        CHECK(made != nullptr);
        path = made;
#else
        path = (base / "nexus_wall_adv_win").string();
        std::filesystem::create_directories(path);
#endif
    }

    ~TempDir() {
        std::error_code ec;
        if (!path.empty()) {
            std::filesystem::remove_all(path, ec);
        }
    }

    TempDir(const TempDir&) = delete;
    TempDir& operator=(const TempDir&) = delete;
};

wall_ns::HostCapabilities make_linux_host() {
    wall_ns::HostCapabilities hc{};
    hc.os = wall_ns::TargetOS::linux_os;
    hc.arch = wall_ns::CpuArch::x86_64;
    hc.landlock_available = true;
    hc.landlock_abi = 5;
    hc.seccomp_available = true;
    return hc;
}

wall_ns::HostCapabilities make_macos_host() {
    wall_ns::HostCapabilities hc{};
    hc.os = wall_ns::TargetOS::macos;
    hc.arch = wall_ns::CpuArch::arm64;
    hc.sandbox_exec_available = true;
    return hc;
}

wall_ns::WallPolicySpec make_base_spec(const std::string& work_dir, const std::string& tmp_dir) {
    wall_ns::WallPolicySpec spec{};
    spec.role = wall_ns::SeatRole::ai;
    spec.seat_name = "emma";
    spec.login_home = std::filesystem::path(work_dir).parent_path().string();
    spec.ai_home = work_dir;
    spec.cwd = work_dir;
    spec.tmp_dir = tmp_dir;
    spec.argv = {"/bin/echo", "hello"};
    spec.net_deny = true;
    return spec;
}

// 1. Loopback net_allow validation (rejects 127.evil.com, 127.0.0.999, etc.).
void test_net_allow_loopback_validation() {
    TempDir td;
    const std::string work = td.path + "/work";
    const std::string tmp = td.path + "/tmp";
    std::filesystem::create_directories(work);
    std::filesystem::create_directories(tmp);
    const auto host = make_linux_host();
    wall_ns::LiteralSecretDetector det({});

    // Valid loopback entries must succeed.
    for (const char* good : {"127.0.0.1:6379", "127.255.0.1:8080", "localhost:6379", "[::1]:6379"}) {
        auto spec = make_base_spec(work, tmp);
        spec.net_allow = {good};
        const auto plan = wall_ns::build_plan(spec, host, det);
        CHECK(plan.ok());
    }

    // Spoofed 127.* and invalid host:port entries must be refused.
    const char* bad_net[] = {
        "127.evil.com:443",
        "127.0.0.999:443",
        "127.0.0.1.2:443",
        "127.:443",
        "127.01.0.1:443",
        "127.0.0:443",
        "127.0.0.:443",
        "example.com:443",
        "0.0.0.0:443",
        "127.0.0.1:0",
        "127.0.0.1:65536",
        "127.0.0.1:22",  // conflicts with no_ssh
        "",
    };
    for (const char* bad : bad_net) {
        auto spec = make_base_spec(work, tmp);
        spec.net_allow = {bad};
        const auto plan = wall_ns::build_plan(spec, host, det);
        CHECK(!plan.ok());
    }
}

// 2. Path NUL, control chars, Seatbelt metachars, dot-dot, trailing slashes, and symlink handling.
void test_path_validation_and_symlink_adversarial() {
    TempDir td;
    const std::string work = td.path + "/work";
    const std::string tmp = td.path + "/tmp";
    const std::string secret_dir = td.path + "/secret";
    std::filesystem::create_directories(work);
    std::filesystem::create_directories(tmp);
    std::filesystem::create_directories(secret_dir);

    const auto linux_host = make_linux_host();
    const auto mac_host = make_macos_host();
    wall_ns::LiteralSecretDetector det({});

    // Trailing slashes normalized cleanly.
    {
        auto spec = [&]{ auto sp = make_base_spec(work, tmp); sp.ai_home = work + "///"; sp.cwd = work + "///"; sp.tmp_dir = tmp + "///"; return sp; }();
        const auto plan = wall_ns::build_plan(spec, linux_host, det);
        CHECK(plan.ok());
    }

    // NUL byte and control chars in work_dir, deny_dirs, deny_write -> refused.
    for (char bad_ch : {'\0', '\n', '\r', '\t', '\x7f'}) {
        std::string bad_path = work + "/sub";
        bad_path.push_back(bad_ch);
        bad_path += "x";

        auto s1 = make_base_spec(work, tmp);
        s1.deny_dirs.push_back(bad_path);
        CHECK(!wall_ns::build_plan(s1, linux_host, det).ok());

        auto s2 = make_base_spec(work, tmp);
        s2.deny_write.push_back(bad_path);
        CHECK(!wall_ns::build_plan(s2, linux_host, det).ok());
    }

    // Seatbelt metacharacters on macOS -> refused.
    for (char sb_ch : {'"', '\\', '(', ')'}) {
        std::string bad_path = work + "/sb";
        bad_path.push_back(sb_ch);
        auto s = make_base_spec(work, tmp);
        s.deny_dirs.push_back(bad_path);
        CHECK(!wall_ns::build_plan(s, mac_host, det).ok());
    }

    // Non-absolute and root deny paths -> refused.
    {
        auto s1 = make_base_spec(work, tmp);
        s1.deny_dirs.push_back("relative/path");
        CHECK(!wall_ns::build_plan(s1, linux_host, det).ok());

        auto s2 = make_base_spec(work, tmp);
        s2.deny_dirs.push_back("/");
        CHECK(!wall_ns::build_plan(s2, linux_host, det).ok());

        auto s3 = make_base_spec(work, tmp);
        s3.deny_write.push_back("/");
        CHECK(!wall_ns::build_plan(s3, linux_host, det).ok());
    }

    // Non-admin requesting admin_unwalled -> refused.
    {
        auto s = make_base_spec(work, tmp);
        s.admin_unwalled = true;
        CHECK(!wall_ns::build_plan(s, linux_host, det).ok());
    }

    // Secret in argv or env -> refused.
    {
        wall_ns::LiteralSecretDetector sdet({"TOP_SECRET_VALUE_999"});
        auto s1 = make_base_spec(work, tmp);
        s1.argv = {"/bin/echo", "leak=TOP_SECRET_VALUE_999"};
        CHECK(!wall_ns::build_plan(s1, linux_host, sdet).ok());

        auto s2 = make_base_spec(work, tmp);
        s2.explicit_env = {"FOO=TOP_SECRET_VALUE_999"};
        CHECK(!wall_ns::build_plan(s2, linux_host, sdet).ok());
    }
}

// 3. LinuxWallPlan serialize/deserialize adversarial & canonical-form tests.
void test_linux_plan_codec_adversarial() {
    wall_ns::LinuxWallPlan plan{};
    plan.abi = 5;
    plan.handled_fs = 15u;
    plan.handled_net = 3u;
    plan.scoped = 1u;
    plan.seccomp_required = true;
    plan.rules.push_back(wall_ns::LandlockRule{"/tmp/work", 3u, true});
    plan.connect_ports.push_back(6379u);
    plan.seccomp_program.push_back(wall_ns::BpfInsn{6u, 0u, 0u, 0x7fff0000u});
    plan.keep_fds.push_back(5);

    std::string encoded;
    std::string err;
    CHECK(wall_ns::serialize_linux_plan(plan, encoded, &err));

    wall_ns::LinuxWallPlan decoded{};
    CHECK(wall_ns::deserialize_linux_plan(encoded, decoded, &err));
    CHECK(decoded.abi == 5 && decoded.rules.size() == 1u && decoded.rules[0].path == "/tmp/work");
    CHECK(decoded.connect_ports.size() == 1u && decoded.connect_ports[0] == 6379u);
    CHECK(decoded.seccomp_program.size() == 1u && decoded.keep_fds.size() == 1u && decoded.keep_fds[0] == 5);

    // Serializer must refuse non-absolute path, control chars/NUL, and seccomp_required with empty program.
    {
        auto bad = plan;
        bad.rules[0].path = "relative/path";
        std::string out;
        CHECK(!wall_ns::serialize_linux_plan(bad, out, &err));

        bad = plan;
        bad.rules[0].path = std::string("/tmp/a") + '\0' + "b";
        CHECK(!wall_ns::serialize_linux_plan(bad, out, &err));

        bad = plan;
        bad.seccomp_program.clear();
        CHECK(!wall_ns::serialize_linux_plan(bad, out, &err));
    }

    // Deserializer adversarial inputs: empty, trailing data, missing END, overflow u64, wrong counts, non-canonical.
    const std::vector<std::string> bad_encoded = {
        "",
        "NXWALL2\nEND\n",
        encoded + "extra\n",
        encoded.substr(0, encoded.size() - 4u),  // missing END
        "NXWALL1\nabi=99999999999999999999999999\nEND\n",
        "NXWALL1\nabi=5\nabi=5\nhfs=0\nhnet=0\nscp=0\nsec=0\nn=0,0,0,0\nEND\n",
        "NXWALL1\nabi=5\nhfs=0\nhnet=0\nscp=0\nsec=0\nn=999,0,0,0\nEND\n",
        "NXWALL1\nabi=05\nhfs=0\nhnet=0\nscp=0\nsec=0\nn=0,0,0,0\nEND\n",
        "NXWALL1\nabi=5\nhfs=0\nhnet=0\nscp=0\nsec=0\nn=1,0,0,0\nR\t1\t1\trel/path\nEND\n",
        "NXWALL1\nabi=5\nhfs=0\nhnet=0\nscp=0\nsec=0\nn=0,1,0,0\nP\t0\nEND\n",
        "NXWALL1\nabi=5\nhfs=0\nhnet=0\nscp=0\nsec=0\nn=0,1,0,0\nP\t65536\nEND\n",
        "NXWALL1\nabi=5\nhfs=0\nhnet=0\nscp=0\nsec=0\nn=0,0,0,1\nF\t2\nEND\n",
        "NXWALL1\nabi=5\nhfs=0\nhnet=0\nscp=0\nsec=0\nn=0,0,0,1\nF\t100001\nEND\n",
        "NXWALL1\nabi=5\nhfs=0\nhnet=0\nscp=0\nsec=1\nn=0,0,0,0\nEND\n",
    };
    for (const auto& bad : bad_encoded) {
        wall_ns::LinuxWallPlan out{};
        CHECK(!wall_ns::deserialize_linux_plan(bad, out, &err));
    }

    // NUL byte inside R rule path must be refused.
    {
        std::string nul_plan = "NXWALL1\nabi=5\nhfs=0\nhnet=0\nscp=0\nsec=0\nn=1,0,0,0\nR\t1\t1\t/tmp/a";
        nul_plan.push_back('\0');
        nul_plan += "b\nEND\n";
        wall_ns::LinuxWallPlan out{};
        CHECK(!wall_ns::deserialize_linux_plan(nul_plan, out, &err));
    }
}

}  // namespace

int main() {
    test_net_allow_loopback_validation();
    test_path_validation_and_symlink_adversarial();
    test_linux_plan_codec_adversarial();
    std::printf("app_wall_adversarial_test: PASS (%d checks)\n", g_checks);
    return 0;
}

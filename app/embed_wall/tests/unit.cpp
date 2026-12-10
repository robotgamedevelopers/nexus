// Unit tests for app/embed_wall: every decision as data, with no sockets, no clock and no processes.
#include "check.h"

#include "egress.h"
#include "embed_wall.h"
#include "leak_scan.h"
#include "plan.h"

#include <cstring>
#include <string>
#include <vector>

using namespace nexus::app::embed_wall;
namespace eg = nexus::app::embed_wall::egress;

namespace {

// ---- egress -------------------------------------------------------------------------------------------------------

void test_parse_head() {
    eg::Head h = eg::parse_head("CONNECT api.anthropic.com:443 HTTP/1.1\r\nHost: api.anthropic.com:443\r\n\r\nTLS");
    CHECK(h.kind == eg::Head::Kind::connect);
    CHECK(h.host == "api.anthropic.com");
    CHECK(h.port == 443);
    CHECK(h.length == std::strlen("CONNECT api.anthropic.com:443 HTTP/1.1\r\nHost: api.anthropic.com:443\r\n\r\n"));

    CHECK(eg::parse_head("CONNECT api.anthropic.com:443 HTTP/1.1\r\n").kind == eg::Head::Kind::need_more);
    CHECK(eg::parse_head(std::string(9000, 'a')).kind == eg::Head::Kind::too_long);
    CHECK(eg::parse_head("GET http://example.com/ HTTP/1.1\r\n\r\n").kind == eg::Head::Kind::not_connect);
    CHECK(eg::parse_head("CONNECT api.anthropic.com HTTP/1.1\r\n\r\n").kind == eg::Head::Kind::malformed);
    CHECK(eg::parse_head("CONNECT api.anthropic.com:0 HTTP/1.1\r\n\r\n").kind == eg::Head::Kind::malformed);
    CHECK(eg::parse_head("CONNECT api.anthropic.com:65536 HTTP/1.1\r\n\r\n").kind == eg::Head::Kind::malformed);
    CHECK(eg::parse_head("CONNECT a:443 HTTP/2\r\n\r\n").kind == eg::Head::Kind::malformed);
    CHECK(eg::parse_head("CONNECT a:443  HTTP/1.1\r\n\r\n").kind == eg::Head::Kind::malformed);
    CHECK(eg::parse_head("CONNECT a\x01:443 HTTP/1.1\r\n\r\n").kind == eg::Head::Kind::malformed);
    eg::Head v6 = eg::parse_head("CONNECT [::1]:443 HTTP/1.1\r\n\r\n");
    CHECK(v6.kind == eg::Head::Kind::connect);
    CHECK(v6.host == "[::1]");
}

void test_hosts() {
    CHECK(eg::normalize_host("API.Anthropic.COM.") == "api.anthropic.com");
    CHECK(eg::normalize_host("1.2.3.4").empty());
    CHECK(eg::normalize_host("[::1]").empty());
    CHECK(eg::normalize_host("a..b").empty());
    CHECK(eg::normalize_host("a_b.com").empty());
    CHECK(eg::normalize_host(std::string(64, 'a') + ".com").empty());
    CHECK(eg::normalize_host("").empty());

    const auto& claude = provider_hosts(Harness::claude);
    CHECK(eg::decide_target("api.anthropic.com", 443, claude).allowed);
    CHECK(eg::decide_target("API.ANTHROPIC.COM.", 443, claude).allowed);
    CHECK(!eg::decide_target("api.anthropic.com", 80, claude).allowed);
    CHECK(!eg::decide_target("evil.api.anthropic.com", 443, claude).allowed);
    CHECK(!eg::decide_target("api.anthropic.com.evil.com", 443, claude).allowed);
    CHECK(!eg::decide_target("statsig.anthropic.com", 443, claude).allowed);
    CHECK(!eg::decide_target("chatgpt.com", 443, claude).allowed);
    CHECK(!eg::decide_target("160.79.104.10", 443, claude).allowed);
    CHECK(!eg::decide_target("[2607:6bc0::10]", 443, claude).allowed);

    const auto& codex = provider_hosts(Harness::codex);
    CHECK(eg::decide_target("chatgpt.com", 443, codex).allowed);
    CHECK(eg::decide_target("auth.openai.com", 443, codex).allowed);
    CHECK(!eg::decide_target("ab.chatgpt.com", 443, codex).allowed);
    CHECK(!eg::decide_target("api.anthropic.com", 443, codex).allowed);

    const auto& agy = provider_hosts(Harness::agy);
    CHECK(eg::decide_target("cloudcode-pa.googleapis.com", 443, agy).allowed);
    CHECK(!eg::decide_target("play.googleapis.com", 443, agy).allowed);
    CHECK(!eg::decide_target("googleapis.com", 443, agy).allowed);

    CHECK(provider_hosts(Harness::probe).empty());
    CHECK(!eg::decide_target("api.anthropic.com", 443, provider_hosts(Harness::probe)).allowed);
}

eg::Address v6(std::initializer_list<int> bytes) {
    std::array<std::uint8_t, 16> b{};
    std::size_t i = 0;
    for (int x : bytes) b[i++] = static_cast<std::uint8_t>(x);
    return eg::Address::v6(b);
}

void test_classify() {
    const std::vector<eg::Address> own = {eg::Address::v4(203, 0, 114, 7), v6({0x26, 0x07, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 9})};
    using C = eg::AddressClass;
    CHECK(eg::classify(eg::Address::v4(160, 79, 104, 10), own) == C::public_unicast);
    CHECK(eg::classify(eg::Address::v4(127, 0, 0, 1), own) == C::loopback);
    CHECK(eg::classify(eg::Address::v4(127, 9, 9, 9), own) == C::loopback);
    CHECK(eg::classify(eg::Address::v4(0, 0, 0, 0), own) == C::unspecified);
    CHECK(eg::classify(eg::Address::v4(10, 1, 2, 3), own) == C::private_net);
    CHECK(eg::classify(eg::Address::v4(172, 16, 0, 1), own) == C::private_net);
    CHECK(eg::classify(eg::Address::v4(172, 32, 0, 1), own) == C::public_unicast);
    CHECK(eg::classify(eg::Address::v4(192, 168, 1, 1), own) == C::private_net);
    CHECK(eg::classify(eg::Address::v4(100, 64, 0, 1), own) == C::shared_cgnat);
    CHECK(eg::classify(eg::Address::v4(100, 127, 255, 1), own) == C::shared_cgnat);
    CHECK(eg::classify(eg::Address::v4(100, 128, 0, 1), own) == C::public_unicast);
    CHECK(eg::classify(eg::Address::v4(169, 254, 169, 254), own) == C::link_local);
    CHECK(eg::classify(eg::Address::v4(224, 0, 0, 1), own) == C::multicast);
    CHECK(eg::classify(eg::Address::v4(255, 255, 255, 255), own) == C::reserved);
    CHECK(eg::classify(eg::Address::v4(192, 0, 2, 1), own) == C::reserved);
    CHECK(eg::classify(eg::Address::v4(203, 0, 114, 7), own) == C::this_machine);
    // IPv6 and the IPv4 inside it
    CHECK(eg::classify(v6({0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 1}), own) == C::loopback);
    CHECK(eg::classify(v6({}), own) == C::unspecified);
    CHECK(eg::classify(v6({0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0xff, 0xff, 127, 0, 0, 1}), own) == C::loopback);
    CHECK(eg::classify(v6({0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0xff, 0xff, 169, 254, 169, 254}), own) == C::link_local);
    CHECK(eg::classify(v6({0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0xff, 0xff, 203, 0, 114, 7}), own) == C::this_machine);
    CHECK(eg::classify(v6({0, 0x64, 0xff, 0x9b, 0, 0, 0, 0, 0, 0, 0, 0, 10, 0, 0, 1}), own) == C::private_net);
    CHECK(eg::classify(v6({0x20, 0x02, 127, 0, 0, 1}), own) == C::loopback);
    CHECK(eg::classify(v6({0xfe, 0x80}), own) == C::link_local);
    CHECK(eg::classify(v6({0xfd, 0x7a, 0x11, 0x5c}), own) == C::private_net);
    CHECK(eg::classify(v6({0xff, 0x02}), own) == C::multicast);
    CHECK(eg::classify(v6({0x20, 0x01, 0x0d, 0xb8}), own) == C::reserved);
    CHECK(eg::classify(v6({0x20, 0x01, 0x00, 0x00, 1}), own) == C::reserved);
    CHECK(eg::classify(v6({0x26, 0x07, 0x6b, 0xc0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0x10}), own) == C::public_unicast);
    CHECK(eg::classify(v6({0x26, 0x07, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 9}), own) == C::this_machine);
    CHECK(eg::classify(v6({0x40}), own) == C::reserved);

    // decide_addresses: every address checked, the first pinned
    eg::Decision d = eg::decide_addresses("api.anthropic.com", {eg::Address::v4(160, 79, 104, 10)}, own);
    CHECK(d.allowed && d.pinned == eg::Address::v4(160, 79, 104, 10));
    d = eg::decide_addresses("api.anthropic.com", {eg::Address::v4(160, 79, 104, 10), eg::Address::v4(127, 0, 0, 1)}, own);
    CHECK(!d.allowed);
    CHECK(d.reason.find("loopback") != std::string::npos);
    CHECK(!eg::decide_addresses("api.anthropic.com", {}, own).allowed);
    CHECK(!eg::decide_addresses("x.com", {eg::Address::v4(203, 0, 114, 7)}, own).allowed);
}

// ---- plans --------------------------------------------------------------------------------------------------------

plan::Paths paths() {
    return {"/opt/stella/harness/claude/claude", "/opt/stella/harness/claude", "/var/stella/state/sessions/s1"};
}

void test_darwin_profile() {
    const plan::DarwinPlan d = plan::darwin_plan(paths(), 41001, 41002, {"--print"});
    const std::string& p = d.profile;
    CHECK(p.find("(deny default)") != std::string::npos);
    CHECK(p.find("(import \"system.sb\")") != std::string::npos);
    CHECK(p.find("(allow process-exec (literal (param \"BINARY\")))") != std::string::npos);
    CHECK(p.find("(allow file-read* file-write* (subpath (param \"SESSION\")))") != std::string::npos);
    CHECK(p.find("(allow file-read* file-map-executable (subpath (param \"INSTALL\")))") != std::string::npos);
    CHECK(p.find("(remote tcp \"localhost:41001\")") != std::string::npos);
    CHECK(p.find("(remote tcp \"localhost:41002\")") != std::string::npos);
    // No wildcard network, no other exec, no home or /tmp, no Keychain
    CHECK(p.find("*:443") == std::string::npos);
    CHECK(p.find("localhost:*") == std::string::npos);
    CHECK(p.find("(remote ip") == std::string::npos);
    CHECK(p.find("(allow process-exec*") == std::string::npos);
    CHECK(p.find("(allow process-exec)") == std::string::npos);
    CHECK(p.find("/Users") == std::string::npos);
    CHECK(p.find("/tmp") == std::string::npos);
    CHECK(p.find("(deny mach-lookup (global-name \"com.apple.SecurityServer\")") != std::string::npos);
    // The deny of the security agents comes after the import, so it wins.
    CHECK(p.find("com.apple.securityd") > p.find("system.sb"));
    // Paths travel only as parameters
    CHECK(p.find("/opt/stella") == std::string::npos);
    CHECK(d.argv.size() == 11u);
    CHECK(d.argv[0] == "/usr/bin/sandbox-exec");
    CHECK(d.argv[8] == p);
    CHECK(d.argv[9] == "/opt/stella/harness/claude/claude");
    CHECK(d.argv[10] == "--print");
    // Fork is denied unless the harness needs it (agy).
    CHECK(p.find("process-fork") == std::string::npos);
    const plan::DarwinPlan forks = plan::darwin_plan(paths(), 41001, 41002, {}, /*allow_fork=*/true);
    CHECK(forks.profile.find("(allow process-fork)") != std::string::npos);
    const plan::DarwinPlan no_mcp = plan::darwin_plan(paths(), 41001, 0, {});
    CHECK(no_mcp.profile.find("localhost:0") == std::string::npos);
}

WallHost linux_host(int abi, bool arm64) {
    WallHost h;
    h.os = WallHost::Os::linux_os;
    h.arm64 = arm64;
    h.landlock_abi = abi;
    h.seccomp_filter = true;
    h.seccomp_user_notif = true;
    h.pidfd_getfd = true;
    return h;
}

plan::LinuxRuntime runtime() {
    plan::LinuxRuntime rt;
    rt.read_dirs = {"/usr/lib", "/etc/ssl"};
    rt.read_files = {"/etc/ld.so.cache", "/dev/urandom"};
    rt.rw_files = {"/dev/null"};
    rt.interp = "/usr/lib/x86_64-linux-gnu/ld-linux-x86-64.so.2";
    rt.proc_self = "/proc/self";
    return rt;
}

// A classic BPF interpreter for the instructions the plan uses, over a seccomp_data image.
struct SeccompData {
    int nr = 0;
    std::uint32_t arch = 0;
    std::uint64_t args[6] = {};
};

std::uint32_t run_bpf(const std::vector<plan::Insn>& prog, const SeccompData& d, bool& bad) {
    unsigned char img[64] = {};
    std::memcpy(img + 0, &d.nr, 4);
    std::memcpy(img + 4, &d.arch, 4);
    for (int i = 0; i < 6; ++i) std::memcpy(img + 16 + 8 * i, &d.args[i], 8);
    std::uint32_t acc = 0;
    std::size_t pc = 0;
    for (int steps = 0; steps < 1000 && pc < prog.size(); ++steps) {
        const plan::Insn& in = prog[pc];
        switch (in.code) {
            case 0x20:  // ld w abs
                if (in.k + 4 > sizeof(img)) {
                    bad = true;
                    return 0;
                }
                std::memcpy(&acc, img + in.k, 4);
                ++pc;
                break;
            case 0x15: pc += 1 + (acc == in.k ? in.jt : in.jf); break;
            case 0x35: pc += 1 + (acc >= in.k ? in.jt : in.jf); break;
            case 0x05: pc += 1 + in.k; break;
            case 0x54: acc &= in.k; ++pc; break;
            case 0x06: return in.k;
            default: bad = true; return 0;
        }
    }
    bad = true;
    return 0;
}

constexpr std::uint32_t kAllow = 0x7fff0000u;
constexpr std::uint32_t kEperm = 0x00050001u;
constexpr std::uint32_t kNotify = 0x7fc00000u;
constexpr std::uint32_t kKill = 0x80000000u;

void test_linux_plan(bool arm64) {
    plan::LinuxPlan lp;
    Status st = plan::linux_plan(paths(), 41001, 41002, linux_host(8, arm64), runtime(), lp);
    CHECK_DETAIL(st.ok, st.message);
    CHECK(lp.abi == 8);
    CHECK((lp.handled_net & plan::ll::kNetConnectTcp) != 0);
    CHECK((lp.handled_net & plan::ll::kNetBindTcp) != 0);
    CHECK(lp.connect_ports.size() == 2u);
    CHECK(lp.scoped == (plan::ll::kScopeAbstractUnix | plan::ll::kScopeSignal));
    bool install_ro = false, session_rw = false, interp_x = false, nothing_else_writes = true, nothing_else_execs = true;
    for (const plan::Rule& r : lp.rules) {
        if (r.path == "/opt/stella/harness/claude") {
            install_ro = r.must && (r.access & plan::ll::kExecute) && !(r.access & plan::ll::kWriteFile) &&
                         !(r.access & plan::ll::kMakeReg);
        } else if (r.path == "/var/stella/state/sessions/s1") {
            session_rw = r.must && (r.access & plan::ll::kWriteFile) && (r.access & plan::ll::kMakeReg) &&
                         !(r.access & plan::ll::kExecute);
        } else if (r.path == "/usr/lib/x86_64-linux-gnu/ld-linux-x86-64.so.2") {
            interp_x = r.must && (r.access & plan::ll::kExecute);
        } else {
            if (r.path != "/dev/null" && (r.access & (plan::ll::kWriteFile | plan::ll::kMakeReg))) {
                nothing_else_writes = false;
            }
            if (r.access & plan::ll::kExecute) nothing_else_execs = false;
        }
        CHECK((r.access & ~lp.handled_fs) == 0);
    }
    CHECK(install_ro);
    CHECK(session_rw);
    CHECK(interp_x);
    CHECK(nothing_else_writes);
    CHECK(nothing_else_execs);

    const std::uint64_t ptr = 0x00007ffd12345678ull;
    plan::patch_exec_pointer(lp, ptr);
    const std::uint32_t audit = arm64 ? 0xc00000b7u : 0xc000003eu;
    struct Nrs {
        int execve, execveat, connect, socket, socketpair, ptrace, sendto, sendmsg, listen, unshare, io_uring_setup,
            read, openat, clone;
    };
    const Nrs n = arm64 ? Nrs{221, 281, 203, 198, 199, 117, 206, 211, 201, 97, 425, 63, 56, 220}
                        : Nrs{59, 322, 42, 41, 53, 101, 44, 46, 50, 272, 425, 0, 257, 56};
    auto run = [&](int nr, std::initializer_list<std::uint64_t> args, std::uint32_t arch = 0) {
        SeccompData d;
        d.nr = nr;
        d.arch = arch ? arch : audit;
        int i = 0;
        for (std::uint64_t a : args) d.args[i++] = a;
        bool bad = false;
        const std::uint32_t r = run_bpf(lp.seccomp, d, bad);
        CHECK(!bad);
        return r;
    };
    // exec: only the launcher's own pointer
    CHECK(run(n.execve, {ptr}) == kAllow);
    CHECK(run(n.execve, {ptr + 8}) == kEperm);
    CHECK(run(n.execve, {ptr & 0xffffffffull}) == kEperm);
    CHECK(run(n.execve, {(ptr & 0xffffffff00000000ull) | 0x1000}) == kEperm);
    CHECK(run(n.execveat, {ptr}) == kEperm);
    // connect goes to the gate
    CHECK(run(n.connect, {3, 0x1000, 16}) == kNotify);
    // sockets
    CHECK(run(n.socket, {2, 1, 0}) == kAllow);           // AF_INET stream
    CHECK(run(n.socket, {10, 1 | 0x80000, 6}) == kAllow);  // AF_INET6 stream|CLOEXEC tcp
    CHECK(run(n.socket, {2, 2, 0}) == kEperm);           // UDP
    CHECK(run(n.socket, {2, 3, 1}) == kEperm);           // raw
    CHECK(run(n.socket, {2, 1, 262}) == kEperm);         // MPTCP
    CHECK(run(n.socket, {1, 1, 0}) == kEperm);           // unix
    CHECK(run(n.socket, {17, 3, 0}) == kEperm);          // packet
    CHECK(run(n.socket, {16, 3, 0}) == kAllow);          // netlink route
    CHECK(run(n.socket, {16, 3, 4}) == kEperm);          // netlink sock_diag
    CHECK(run(n.socketpair, {1, 1, 0}) == kAllow);
    CHECK(run(n.socketpair, {2, 1, 0}) == kEperm);
    // a connect hidden in a send
    CHECK(run(n.sendto, {3, 0, 10, 0x20000000u}) == kEperm);
    CHECK(run(n.sendto, {3, 0, 10, 0}) == kAllow);
    CHECK(run(n.sendmsg, {3, 0, 0x20000000u}) == kEperm);
    CHECK(run(n.sendmsg, {3, 0, 0x40}) == kAllow);
    CHECK(run(n.listen, {3, 5}) == kEperm);
    // refused outright
    CHECK(run(n.ptrace, {}) == kEperm);
    // kcmp and the pidfd family: a walled process must not reach the exec helper's (or anyone's) descriptors
    for (int nr : {arm64 ? 272 : 312, 424, 434, 438, 440, 448}) CHECK_DETAIL(run(nr, {}) == kEperm, std::to_string(nr));
    CHECK(run(n.unshare, {}) == kEperm);
    CHECK(run(n.io_uring_setup, {}) == kEperm);
    // ordinary calls pass
    CHECK(run(n.read, {0, 0, 0}) == kAllow);
    CHECK(run(n.openat, {0, 0, 0}) == kAllow);
    CHECK(run(n.clone, {0}) == kAllow);
    // a foreign architecture is killed; x32 on x86_64 too
    CHECK(run(n.read, {}, 0x40000003u) == kKill);
    if (!arm64) CHECK(run(0x40000000 + 1, {}) == kKill);
}

void test_linux_plan_refusals() {
    plan::LinuxPlan lp;
    CHECK(!plan::linux_plan(paths(), 1, 2, linux_host(3, false), runtime(), lp).ok);  // no TCP rules before ABI 4
    WallHost no_notif = linux_host(8, false);
    no_notif.seccomp_user_notif = false;
    CHECK(!plan::linux_plan(paths(), 1, 2, no_notif, runtime(), lp).ok);
    WallHost no_getfd = linux_host(8, false);
    no_getfd.pidfd_getfd = false;
    CHECK(!plan::linux_plan(paths(), 1, 2, no_getfd, runtime(), lp).ok);
    plan::Paths outside = paths();
    outside.binary = "/usr/bin/sh";
    CHECK(plan::linux_plan(outside, 1, 2, linux_host(8, false), runtime(), lp).code == "binary_outside_install");
    plan::Paths overlap = paths();
    overlap.session_dir = "/opt/stella/harness/claude/session";
    CHECK(plan::linux_plan(overlap, 1, 2, linux_host(8, false), runtime(), lp).code == "session_overlaps_install");
    plan::Paths dots = paths();
    dots.session_dir = "/var/stella/../etc";
    CHECK(plan::linux_plan(dots, 1, 2, linux_host(8, false), runtime(), lp).code == "bad_path");
    CHECK(!plan::bad_path("relative").empty());
    CHECK(!plan::bad_path("/a\"b").empty());
    CHECK(plan::bad_path("/a/b").empty());

    WallHost mac;
    mac.os = WallHost::Os::macos;
    CHECK(!wall_available(mac).ok);
    mac.sandbox_exec = true;
    CHECK(wall_available(mac).ok);
    WallHost other;
    CHECK(!wall_available(other).ok);
    CHECK(wall_available(linux_host(4, false)).ok);
    CHECK(wall_available(linux_host(4, false)).code.empty());
    CHECK(wall_available(linux_host(3, false)).code == "wall_unavailable");
}

// ---- gate ---------------------------------------------------------------------------------------------------------

std::vector<std::uint8_t> sin4(std::uint8_t a, std::uint8_t b, std::uint8_t c, std::uint8_t d, std::uint16_t port) {
    std::vector<std::uint8_t> s(16, 0);
    s[0] = 2;
    s[2] = static_cast<std::uint8_t>(port >> 8);
    s[3] = static_cast<std::uint8_t>(port & 0xff);
    s[4] = a;
    s[5] = b;
    s[6] = c;
    s[7] = d;
    return s;
}

std::vector<std::uint8_t> sin6(std::initializer_list<int> addr, std::uint16_t port) {
    std::vector<std::uint8_t> s(28, 0);
    s[0] = 10;
    s[2] = static_cast<std::uint8_t>(port >> 8);
    s[3] = static_cast<std::uint8_t>(port & 0xff);
    std::size_t i = 8;
    for (int x : addr) s[i++] = static_cast<std::uint8_t>(x);
    return s;
}

void test_gate() {
    const std::vector<std::uint16_t> ports = {41001, 41002};
    auto ok = [&](const std::vector<std::uint8_t>& s) { return plan::gate_decide(s.data(), s.size(), ports).allow; };
    CHECK(ok(sin4(127, 0, 0, 1, 41001)));
    CHECK(ok(sin4(127, 0, 0, 1, 41002)));
    CHECK(!ok(sin4(127, 0, 0, 1, 22)));
    CHECK(!ok(sin4(127, 0, 0, 2, 41001)));         // other loopback addresses are other listeners
    CHECK(!ok(sin4(192, 168, 1, 20, 41001)));      // the same port on another address: Landlock's gap, closed here
    CHECK(!ok(sin4(160, 79, 104, 10, 443)));
    CHECK(!ok(sin4(0, 0, 0, 0, 41001)));
    CHECK(ok(sin6({0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 1}, 41001)));
    CHECK(ok(sin6({0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0xff, 0xff, 127, 0, 0, 1}, 41002)));
    CHECK(!ok(sin6({0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0xff, 0xff, 10, 0, 0, 1}, 41001)));
    CHECK(!ok(sin6({0x26, 0x07}, 41001)));
    CHECK(!ok(sin6({}, 41001)));
    std::vector<std::uint8_t> unix_addr(20, 0);
    unix_addr[0] = 1;
    CHECK(!ok(unix_addr));
    std::vector<std::uint8_t> unspec(16, 0);
    CHECK(!ok(unspec));
    std::vector<std::uint8_t> short4 = sin4(127, 0, 0, 1, 41001);
    short4.resize(8);
    CHECK(!ok(short4));
    CHECK(!plan::gate_decide(nullptr, 0, ports).allow);
    CHECK(!plan::gate_decide(sin4(127, 0, 0, 1, 0).data(), 16, {0}).allow);
    const plan::GateDecision d = plan::gate_decide(sin4(192, 168, 1, 20, 41001).data(), 16, ports);
    CHECK(d.reason.find("192.168.1.20:41001") != std::string::npos);
}

// ---- leak scan ----------------------------------------------------------------------------------------------------

void test_leak_forms() {
    const std::string token = "sk-ant-oat01-ABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789abcdefghij_-xyz";
    const std::vector<leak::Form> forms = leak::forms_of(token);
    CHECK(forms.size() >= 7u);
    CHECK(leak::forms_of("short").empty());
    auto found = [&](const std::string& text) { return !leak::scan_text(text, forms, "t").empty(); };
    CHECK(found("log: " + token + " end"));
    CHECK(found("Authorization: Bearer " + leak::base64(token, false, true)));
    CHECK(found(leak::base64(token, true, false)));
    // The token inside a longer blob, base64'd whole, at every alignment
    for (int pre = 0; pre < 6; ++pre) {
        const std::string blob = std::string(static_cast<std::size_t>(pre), 'x') + "{\"t\":\"" + token + "\"}";
        CHECK_DETAIL(found(leak::base64(blob, false, true)), "prefix " + std::to_string(pre));
        CHECK_DETAIL(found(leak::base64(blob, true, false)), "prefix " + std::to_string(pre));
    }
    std::string hex;
    for (char ch : token) {
        const auto c = static_cast<unsigned char>(ch);
        const char* h = "0123456789abcdef";
        hex.push_back(h[c >> 4]);
        hex.push_back(h[c & 15]);
    }
    CHECK(found(hex));
    CHECK(!found("nothing here but sk-ant-oat01-ABCDEFG"));
    // A finding names the form, never the bytes
    for (const leak::Finding& f : leak::scan_text(token, forms, "where")) {
        CHECK(f.form.find(token) == std::string::npos);
        CHECK(f.where == "where");
    }
    CHECK(leak::base64("", false, true).empty());
    CHECK(leak::base64("f", false, true) == "Zg==");
    CHECK(leak::base64("fo", false, true) == "Zm8=");
    CHECK(leak::base64("foo", false, true) == "Zm9v");
    CHECK(leak::base64("\xfb\xff", true, false) == "-_8");
}

}  // namespace

int main() {
    test_parse_head();
    test_hosts();
    test_classify();
    test_darwin_profile();
    test_linux_plan(false);
    test_linux_plan(true);
    test_linux_plan_refusals();
    test_gate();
    test_leak_forms();
    return wall_check::finish("embed_wall_unit");
}

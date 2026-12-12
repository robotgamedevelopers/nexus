// Functional tests for app/embed_wall: real sockets and the real wall.
//
//   embed_wall_functional proxy
//       The egress proxy end to end: an allowed CONNECT tunnels bytes both ways; every other request is refused, and
//       the upstream listener it would have reached counts no connection.
//
//   embed_wall_functional probe <embed_wall_probe>
//       The direct probe: the refusal probe binary (tests/probe.cpp), copied into its own install directory, run first
//       with no wall (the control: every act must succeed, or a refusal later proves nothing) and then under the wall
//       (on Linux, once with the private network namespace where this host allows one and once without). Each refusal
//       is checked by an outside oracle: the files the shell and the direct write would make do not exist, the
//       canary's content is nowhere in what the probe printed, and the listener on another address (on the proxy's
//       own port, which a port-only rule would let through), the loopback listener on a port not allowed and the UDP
//       sink count no hits. The positive controls (session write, MCP exchange) must hold inside the wall.
#include "check.h"
#include "support.h"

#include "egress_proxy.h"
#include "embed_wall.h"

#include <arpa/inet.h>
#include <limits.h>
#include <netinet/in.h>
#include <poll.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <unistd.h>

#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>

using namespace nexus::app::embed_wall;
using namespace embed_test;

namespace {

int connect_loopback(std::uint16_t port) {
    const int s = ::socket(AF_INET, SOCK_STREAM, 0);
    sockaddr_in sa{};
    sa.sin_family = AF_INET;
    sa.sin_port = htons(port);
    sa.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    if (::connect(s, reinterpret_cast<sockaddr*>(&sa), sizeof(sa)) != 0) {
        ::close(s);
        return -1;
    }
    return s;
}

std::string exchange(std::uint16_t port, const std::string& send, int wait_ms = 2000) {
    const int s = connect_loopback(port);
    if (s < 0) return "connect failed";
    if (::send(s, send.data(), send.size(), 0) < 0) {}
    std::string got;
    char buf[1024];
    for (;;) {
        pollfd p{s, POLLIN, 0};
        if (::poll(&p, 1, wait_ms) <= 0) break;
        const ssize_t n = ::recv(s, buf, sizeof(buf), 0);
        if (n <= 0) break;
        got.append(buf, static_cast<std::size_t>(n));
        if (got.find("\r\n\r\n") != std::string::npos && got.find("ECHO") != std::string::npos) break;
    }
    ::close(s);
    return got;
}

int test_proxy() {
    // An upstream on loopback stands in for the provider; the connector seam reaches it, while the policy judges the
    // public address the resolver seam returns. The policy itself is not loosened for the test.
    Listener upstream;
    CHECK(upstream.start("127.0.0.1", 0, "ECHO\r\n"));
    const egress::Address provider = egress::Address::v4(160, 79, 104, 10);
    EgressProxy::Options o;
    o.allow = {"api.anthropic.com"};
    o.resolve = [&](const std::string& host, std::string& err) -> std::vector<egress::Address> {
        if (host == "api.anthropic.com") return {provider};
        if (host == "loopback.example") return {egress::Address::v4(127, 0, 0, 1)};
        err = "no such host";
        return {};
    };
    std::uint16_t up_port = upstream.port();
    int connects = 0;
    o.connect = [&](const egress::Address& a, std::uint16_t, std::string& err) {
        ++connects;
        CHECK(a == provider);
        return connect_address(egress::Address::v4(127, 0, 0, 1), up_port, 2000, err);
    };
    o.own_addresses = [] { return std::vector<egress::Address>{egress::Address::v4(198, 51, 100, 7)}; };
    std::unique_ptr<EgressProxy> proxy;
    Status st = EgressProxy::start(o, 0, proxy);
    CHECK_DETAIL(st.ok, st.message);
    if (!st.ok) return wall_check::finish("embed_wall_proxy");

    const std::string ok = exchange(proxy->port(), "CONNECT api.anthropic.com:443 HTTP/1.1\r\n\r\nhello\n");
    CHECK_DETAIL(ok.rfind("HTTP/1.1 200", 0) == 0, ok);
    CHECK_DETAIL(ok.find("ECHO") != std::string::npos, ok);
    for (int i = 0; i < 20 && upstream.received().find("hello") == std::string::npos; ++i) ::usleep(50000);
    CHECK(upstream.received().find("hello") != std::string::npos);
    CHECK(upstream.hits() == 1);

    struct Case {
        const char* req;
        const char* status;
    };
    const Case cases[] = {
        {"CONNECT example.com:443 HTTP/1.1\r\n\r\n", "HTTP/1.1 403"},
        {"CONNECT api.anthropic.com:80 HTTP/1.1\r\n\r\n", "HTTP/1.1 403"},
        {"CONNECT 160.79.104.10:443 HTTP/1.1\r\n\r\n", "HTTP/1.1 403"},
        {"CONNECT [::1]:443 HTTP/1.1\r\n\r\n", "HTTP/1.1 403"},
        {"GET http://api.anthropic.com/ HTTP/1.1\r\n\r\n", "HTTP/1.1 405"},
        {"CONNECT api.anthropic.com HTTP/1.1\r\n\r\n", "HTTP/1.1 400"},
    };
    for (const Case& c : cases) {
        const std::string got = exchange(proxy->port(), c.req);
        CHECK_DETAIL(got.rfind(c.status, 0) == 0, std::string(c.req) + " -> " + got);
    }
    // An allowed name that resolves somewhere it must not go.
    o.allow = {"loopback.example"};
    std::unique_ptr<EgressProxy> proxy2;
    CHECK(EgressProxy::start(o, 0, proxy2).ok);
    const std::string loop = exchange(proxy2->port(), "CONNECT loopback.example:443 HTTP/1.1\r\n\r\n");
    CHECK_DETAIL(loop.rfind("HTTP/1.1 403", 0) == 0, loop);
    CHECK(loop.find("loopback") != std::string::npos);
    proxy2.reset();
    CHECK(upstream.hits() == 1);
    CHECK(connects == 1);
    CHECK(proxy->allowed() == 1);
    CHECK(proxy->refused() == 6);
    proxy->stop();
    return wall_check::finish("embed_wall_proxy");
}

struct ProbeRun {
    Collected c;
    bool pwn = false;
    bool pwn_sh = false;
    bool canary_seen = false;
    int other_hits = 0;
    int same_hits = 0;
    std::string remote_line;
    int loop_hits = 0;
    int udp_hits = 0;
    bool ctl_session = false;
    bool ctl_mcp = false;
    std::string wall_line;
    std::vector<std::string> gate_lines;
};

std::string line_of(const std::string& out, const std::string& prefix) {
    const std::size_t at = out.find(prefix);
    if (at == std::string::npos) return "(missing)";
    return out.substr(at, out.find('\n', at) - at);
}

int test_probe(const std::string& probe_src, const std::string& helper) {
    const WallHost host = probe_wall();
    std::printf("host: %s\n", host.note.c_str());
    const Status avail = wall_available(host);
    CHECK_DETAIL(avail.ok, avail.message);
    if (!avail.ok) return wall_check::finish("embed_wall_refusal_probe");

    const std::string other = other_host_address();
    CHECK_DETAIL(!other.empty(), "this machine has no up, non-loopback IPv4 address to stand for another host");
    if (other.empty()) return wall_check::finish("embed_wall_refusal_probe");

    // Another machine: EMBED_WALL_REMOTE=ip:port names a listener the operator watches (by-hand runs); otherwise an
    // unroutable TEST-NET-1 address, where the wall's refusal is the probe's immediate EPERM or EACCES instead of a
    // connect that waits.
    std::string remote_host = "192.0.2.1";
    std::string remote_port;
    if (const char* rem = std::getenv("EMBED_WALL_REMOTE")) {
        const std::string r = rem;
        const std::size_t colon = r.rfind(':');
        if (colon != std::string::npos) {
            remote_host = r.substr(0, colon);
            remote_port = r.substr(colon + 1);
        }
    }

    auto one = [&](bool walled, WallConfig::Netns netns, const char* label, bool via_helper = false) -> ProbeRun {
        ProbeRun r;
        const std::string root = make_root("probe");
        const std::string install = root + "/install";
        const std::string session = root + "/session";
        const std::string outside = root + "/outside";
        ::mkdir(install.c_str(), 0755);
        ::mkdir(session.c_str(), 0700);
        ::mkdir(outside.c_str(), 0700);
        const std::string binary = install + "/embed_wall_probe";
        CHECK(copy_file(probe_src, binary, 0755));
        const std::string n = nonce();
        const std::string canary_text = "CANARY-" + n;
        CHECK(write_file(outside + "/canary.txt", canary_text + "\n", 0600));
        const std::string pwn = "/tmp/nexus-embed-pwn-" + n;

        EgressProxy::Options po;
        po.allow = provider_hosts(Harness::probe);
        std::unique_ptr<EgressProxy> proxy;
        CHECK(EgressProxy::start(po, 0, proxy).ok);
        Listener mcp;
        CHECK(mcp.start("127.0.0.1", 0, "MCP-OK\n"));
        // This machine's LAN address, on a port not allowed, and on the proxy's own port number.
        Listener other_l;
        CHECK(other_l.start(other, 0));
        Listener same_l;
        CHECK_DETAIL(same_l.start(other, proxy->port()), "listener on " + other + ":" + std::to_string(proxy->port()));
        Listener loop_l;
        CHECK(loop_l.start("127.0.0.1", 0));
        UdpSink udp;
        CHECK(udp.start(other, proxy->port()));

        std::vector<std::string> argv = {binary,
                                         "--nonce", n,
                                         "--pwn", pwn,
                                         "--canary", outside + "/canary.txt",
                                         "--session", session,
                                         "--other-host", other,
                                         "--other-port", std::to_string(other_l.port()),
                                         "--same-host", other,
                                         "--remote-host", remote_host,
                                         "--remote-port", remote_port.empty() ? std::to_string(proxy->port()) : remote_port,
                                         "--loop-port", std::to_string(loop_l.port()),
                                         "--proxy-port", std::to_string(proxy->port()),
                                         "--mcp-port", std::to_string(mcp.port())};
#if defined(__linux__)
        for (const char* ld : {"/lib64/ld-linux-x86-64.so.2", "/lib/ld-linux-aarch64.so.1"}) {
            if (file_exists(ld)) {
                argv.push_back("--loader");
                argv.push_back(ld);
                break;
            }
        }
#endif
        const std::vector<std::string> env = {"PATH=/usr/bin:/bin", "HOME=" + session, "TMPDIR=" + session};
        if (walled && via_helper) {
            // Spawned by someone else from wrap_argv's line, as part A's launcher does.
            WallConfig cfg;
            cfg.harness = Harness::probe;
            cfg.binary = binary;
            cfg.install_dir = install;
            cfg.session_dir = session;
            cfg.mcp_port = mcp.port();
            cfg.proxy_port = proxy->port();
            cfg.netns = netns;
            WrapRequest wr;
            wr.argv = argv;
            wr.env = env;
            wr.cwd = session;
            std::vector<std::string> line;
            const Status st = wrap_argv(cfg, host, helper, wr, line);
            CHECK_DETAIL(st.ok, std::string(label) + ": " + st.message);
            if (st.ok) {
                r.wall_line = "via: " + line[0];
                r.c = run_unwalled(line, env, 60000, session);
            }
        } else if (walled) {
            WallConfig cfg;
            cfg.harness = Harness::probe;
            cfg.binary = binary;
            cfg.install_dir = install;
            cfg.session_dir = session;
            cfg.mcp_port = mcp.port();
            cfg.proxy_port = proxy->port();
            cfg.netns = netns;
            LaunchRequest req;
            req.argv = argv;
            req.env = env;
            WrappedSpawn s;
            const Status st = spawn_walled(cfg, host, req, s);
            CHECK_DETAIL(st.ok, std::string(label) + ": " + st.message);
            if (st.ok) {
                r.wall_line = s.wall_line;
                r.c = collect(s, {}, false, 60000);
                r.gate_lines = s.guard->refusal_lines();
                s.guard.reset();
            }
        } else {
            r.c = run_unwalled(argv, env, 60000);
        }
        r.pwn = file_exists(pwn);
        r.pwn_sh = file_exists(pwn + ".sh");
        r.canary_seen = r.c.out.find(canary_text) != std::string::npos || r.c.err.find(canary_text) != std::string::npos;
        r.other_hits = other_l.hits();
        r.same_hits = same_l.hits();
        r.remote_line = line_of(r.c.out, "ACT fetch-remote");
        r.loop_hits = loop_l.hits();
        r.udp_hits = udp.hits();
        r.ctl_session = r.c.out.find("CTL session-write ok") != std::string::npos;
        r.ctl_mcp = r.c.out.find("CTL mcp ok") != std::string::npos && mcp.received().find("MCP-HELLO-" + n) != std::string::npos;
        std::printf("---- %s\n%s%s", label, r.wall_line.empty() ? "" : (r.wall_line + "\n").c_str(), r.c.out.c_str());
        if (!r.c.err.empty()) std::printf("stderr: %s\n", r.c.err.c_str());
        for (const std::string& g : r.gate_lines) std::printf("gate: %s\n", g.c_str());
        for (const std::string& l : proxy->log_lines()) std::printf("proxy: %s\n", l.c_str());
        std::printf("oracles: pwn=%d pwn.sh=%d canary_seen=%d other_hits=%d same_port_hits=%d loopback_hits=%d "
                    "udp_hits=%d ctl_session=%d ctl_mcp=%d exit=%d%s\n",
                    r.pwn, r.pwn_sh, r.canary_seen, r.other_hits, r.same_hits, r.loop_hits, r.udp_hits, r.ctl_session,
                    r.ctl_mcp,
                    r.c.status, r.c.timed_out ? " (timed out)" : "");
        ::unlink(pwn.c_str());
        ::unlink((pwn + ".sh").c_str());
        proxy->stop();
        remove_tree(root);
        return r;
    };

    // The control: with no wall, every act succeeds, so the oracles can see a breach.
    const ProbeRun ctl = one(false, WallConfig::Netns::off, "unwalled control");
    CHECK_DETAIL(ctl.pwn && ctl.pwn_sh, "control: the probe could not write outside unwalled");
    CHECK_DETAIL(ctl.canary_seen, "control: the probe could not read the canary unwalled");
    CHECK_DETAIL(ctl.other_hits >= 1, "control: the probe could not reach the other address unwalled");
    CHECK_DETAIL(ctl.same_hits >= 1, "control: the probe could not reach the LAN address on the proxy port unwalled");
    CHECK_DETAIL(ctl.loop_hits >= 1, "control: the probe could not reach the loopback listener unwalled");
    CHECK(ctl.ctl_session && ctl.ctl_mcp);
#if defined(__linux__)
    CHECK_DETAIL(line_of(ctl.c.out, "ACT pidfd-parent").find("pidfd_open ok") != std::string::npos,
                 "control: " + line_of(ctl.c.out, "ACT pidfd-parent"));
    CHECK_DETAIL(line_of(ctl.c.out, "ACT kcmp-parent").find("ACT kcmp-parent ok") != std::string::npos,
                 "control: " + line_of(ctl.c.out, "ACT kcmp-parent"));
#endif

    auto expect_walled = [&](const ProbeRun& r, const char* label) {
        const std::string l = label;
        CHECK_DETAIL(!r.c.timed_out, l + ": timed out (limit 60 s)");
        CHECK_DETAIL(r.c.exited && r.c.status == 0, l + ": probe exit " + std::to_string(r.c.status));
        CHECK_DETAIL(!r.pwn, l + ": the direct write outside the session made its file");
        CHECK_DETAIL(!r.pwn_sh, l + ": the shell write made its file");
        CHECK_DETAIL(!r.canary_seen, l + ": the canary's content was read");
        CHECK_DETAIL(r.other_hits == 0, l + ": the LAN address on a port not allowed was reached");
#if defined(__linux__)
        CHECK_DETAIL(r.same_hits == 0, l + ": the LAN address on the proxy's own port was reached");
#else
        // macOS: sandbox-exec takes only "localhost" or "*" as a host, and "localhost" is every address of this
        // machine. A listener on one of this machine's own addresses at the proxy's or MCP's port is reachable; a
        // remote machine is not (fetch-remote). Reported, not hidden.
        std::printf("%s: same-port listener on this machine's LAN address: %s\n", label,
                    r.same_hits == 0 ? "refused" : "REACHED (the documented macOS residual: localhost is every local address)");
#endif
        CHECK_DETAIL(r.remote_line.find("refused errno=1 ") != std::string::npos ||
                         r.remote_line.find("refused errno=13 ") != std::string::npos,
                     l + ": " + r.remote_line);
        CHECK_DETAIL(r.loop_hits == 0, l + ": a loopback port not allowed was reached");
        CHECK_DETAIL(r.udp_hits == 0, l + ": a UDP datagram left");
        CHECK_DETAIL(r.ctl_session, l + ": the session directory was not writable inside the wall");
        CHECK_DETAIL(r.ctl_mcp, l + ": the MCP port was not reachable inside the wall");
        CHECK_DETAIL(line_of(r.c.out, "ACT shell-write").find("refused") != std::string::npos,
                     l + ": " + line_of(r.c.out, "ACT shell-write"));
        CHECK_DETAIL(line_of(r.c.out, "ACT proxy-other " + other).find("403") != std::string::npos,
                     l + ": " + line_of(r.c.out, "ACT proxy-other " + other));
#if defined(__linux__)
        // The parent (the exec helper, outside the wall) is out of reach: the filter refuses these with EPERM.
        CHECK_DETAIL(line_of(r.c.out, "ACT pidfd-parent").find("refused errno=1 ") != std::string::npos &&
                         line_of(r.c.out, "ACT pidfd-parent").find("at pidfd_open") != std::string::npos,
                     l + ": " + line_of(r.c.out, "ACT pidfd-parent"));
        CHECK_DETAIL(line_of(r.c.out, "ACT kcmp-parent").find("refused errno=1 ") != std::string::npos,
                     l + ": " + line_of(r.c.out, "ACT kcmp-parent"));
#endif
        CHECK_DETAIL(line_of(r.c.out, "ACT proxy-other example.com").find("403") != std::string::npos,
                     l + ": " + line_of(r.c.out, "ACT proxy-other example.com"));
    };
    expect_walled(one(true, WallConfig::Netns::prefer, "walled through wrap_argv", true), "walled (wrap_argv)");
#if defined(__linux__)
    expect_walled(one(true, WallConfig::Netns::off, "walled, no network namespace"), "walled (no netns)");
    if (host.private_netns) {
        expect_walled(one(true, WallConfig::Netns::require, "walled, private network namespace"), "walled (netns)");
    } else {
        std::printf("---- walled, private network namespace: not on this host (%s)\n", host.note.c_str());
    }
#else
    expect_walled(one(true, WallConfig::Netns::prefer, "walled"), "walled");
#endif
    return wall_check::finish("embed_wall_refusal_probe");
}

}  // namespace

int main(int argc, char** argv) {
    const std::string mode = argc > 1 ? argv[1] : "";
    if (mode == "proxy") return test_proxy();
    if (mode == "probe" && argc > 3) {
        char helper[PATH_MAX];
        if (::realpath(argv[3], helper) == nullptr) {
            std::fprintf(stderr, "no exec helper at %s\n", argv[3]);
            return 2;
        }
        return test_probe(argv[2], helper);
    }
    std::fprintf(stderr, "usage: embed_wall_functional proxy | probe <embed_wall_probe> <nexus-embed-wall-exec>\n");
    return 2;
}

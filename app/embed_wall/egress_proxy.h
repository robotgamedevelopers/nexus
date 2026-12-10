// nexus embed, part B: the in-library egress proxy (a C++ port of the rules in drivers/claude/src/egress.ts, narrowed
// to a host allow-list). One per session, listening on 127.0.0.1 on an ephemeral port; the CLI is pointed at it with
// HTTPS_PROXY, and the wall lets the CLI connect to this port and the MCP port only.
//
// It serves HTTP CONNECT only (egress.h decides), resolves each allowed name itself, checks every address, connects
// to the address it checked and then relays bytes both ways without looking at them (TLS end to end).
// Every decision is logged as one line naming the host and the outcome, never anything else from the stream.
#pragma once

#include "egress.h"
#include "embed_wall.h"

#include <atomic>
#include <condition_variable>
#include <cstdint>
#include <functional>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

namespace nexus::app::embed_wall {

class EgressProxy {
public:
    struct Options {
        std::vector<std::string> allow;  // provider_hosts(harness)
        // Seams, real by default. resolve: getaddrinfo, TCP, all families. connect: a TCP connect to the checked
        // address with a 10 s limit, returning a connected descriptor or -1 with the cause. own: getifaddrs.
        std::function<std::vector<egress::Address>(const std::string& host, std::string& err)> resolve;
        std::function<int(const egress::Address& a, std::uint16_t port, std::string& err)> connect;
        std::function<std::vector<egress::Address>()> own_addresses;
        std::function<void(const std::string& line)> log;
        int head_timeout_ms = 10000;  // a client that has not sent its whole head by then is dropped
    };

    // Listens on 127.0.0.1 (port 0: the kernel picks one).
    static Status start(Options opts, std::uint16_t port, std::unique_ptr<EgressProxy>& out);

    ~EgressProxy();
    EgressProxy(const EgressProxy&) = delete;
    EgressProxy& operator=(const EgressProxy&) = delete;

    std::uint16_t port() const { return port_; }

    // Serves another listening socket too (the listener a private network namespace's child made); takes ownership.
    Status serve_listener(int listen_fd);

    // Stops accepting, ends every open tunnel and waits for them.
    void stop();

    std::uint64_t allowed() const { return allowed_.load(); }
    std::uint64_t refused() const { return refused_.load(); }
    std::vector<std::string> log_lines() const;

private:
    explicit EgressProxy(Options opts);
    void accept_loop();
    void serve(int client);
    void note(const std::string& line);
    void track(int fd);
    void untrack(int fd);

    Options opts_;
    std::uint16_t port_ = 0;
    std::vector<int> listeners_;
    int wake_[2] = {-1, -1};
    std::thread acceptor_;
    std::atomic<bool> stopping_{false};
    std::atomic<std::uint64_t> allowed_{0};
    std::atomic<std::uint64_t> refused_{0};
    mutable std::mutex mu_;
    std::condition_variable idle_;
    std::vector<int> open_fds_;
    int active_ = 0;
    std::vector<std::string> lines_;
};

// The real seams, for callers who wrap them.
std::vector<egress::Address> resolve_host(const std::string& host, std::string& err);
int connect_address(const egress::Address& a, std::uint16_t port, int timeout_ms, std::string& err);
std::vector<egress::Address> own_interface_addresses();

// Copies bytes both ways until both sides have closed (half-close passed on); used by the proxy and the namespace
// relays.
void relay_both_ways(int a, int b);

}  // namespace nexus::app::embed_wall

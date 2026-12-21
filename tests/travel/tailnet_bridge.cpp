// POSIX travel fixture. Only the testhooks build provides the in-process control,
// DERP and STUN servers. Never consult a host daemon or a configured tailnet.
#include "nts_test_hooks.h"

#include <arpa/inet.h>
#include <sys/socket.h>
#include <unistd.h>

#include <atomic>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <memory>
#include <string>
#include <thread>

namespace travel {
namespace fs = std::filesystem;
using namespace std::chrono_literals;

struct TailnetBridge {
    struct End {
        int fd = -1;
        sockaddr_in peer{};
        int node = 0;
        int udp = 0;

        bool bind_local(unsigned short peer_port) {
            fd = socket(AF_INET, SOCK_DGRAM, 0);
            peer.sin_family = AF_INET;
            peer.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
            if (fd < 0 || bind(fd, reinterpret_cast<const sockaddr*>(&peer), sizeof peer) != 0)
                return false;
            peer.sin_port = htons(peer_port);
            return true;
        }

        bool close_node() {
            char err[512]{};
            if (node > 0 && nts_close(node, err, sizeof err) != 0) {
                std::fprintf(stderr, "travel node close: %s\n", err);
                return false;
            }
            node = udp = 0;
            return true;
        }
    } client, server;

    fs::path root;
    char control[256]{};
    bool owns_control = false;
    std::string client_addresses;
    std::atomic<bool> quit{false};
    std::thread worker;

    void join() {
        quit = true;
        if (worker.joinable())
            worker.join();
    }

    ~TailnetBridge() {
        join();
        for (End* e : {&client, &server}) {
            e->close_node();
            if (e->fd >= 0)
                close(e->fd);
        }
        char err[512]{};
        if (owns_control && nts_test_control_stop(err, sizeof err) != 0)
            std::fprintf(stderr, "travel control stop: %s\n", err);
        std::error_code ec;
        if (!root.empty())
            fs::remove_all(root, ec);
    }

    bool open_node(End& e, const char* name) {
        const auto dir = (root / name).string();
        nts_start_params params{};
        params.dir = dir.c_str();
        params.hostname = name;
        params.control_url = control;
        char err[512]{};
        e.node = nts_start(&params, err, sizeof err);
        nts_status status{};
        const auto until = std::chrono::steady_clock::now() + 30s;
        while (e.node > 0 && std::chrono::steady_clock::now() < until) {
            if (nts_status_wait(e.node, status.generation, 250, &status, err, sizeof err) == NTS_ERROR)
                break;
            if (status.state == NTS_STATE_READY) {
                // Each node has its own userspace network stack.
                e.udp = nts_listen_udp(e.node, 7002, err, sizeof err);
                if (e.udp > 0)
                    return true;
                break;
            }
            if (status.state == NTS_STATE_FAILED || status.state == NTS_STATE_EXPIRED)
                break;
        }
        std::fprintf(stderr, "travel %s state %d: %s\n", name, status.state, err);
        return false;
    }

    bool open_client() {
        if (!open_node(client, "travel-client"))
            return false;
        char err[512]{};
        nts_peer c{}, s{};
        const auto until = std::chrono::steady_clock::now() + 30s;
        while (std::chrono::steady_clock::now() < until) {
            if (nts_peer_find(server.node, "travel-client.tailnet.example", &c, 250, err, sizeof err) == 1 &&
                nts_peer_find(client.node, "travel-server.tailnet.example", &s, 250, err, sizeof err) == 1 &&
                c.addresses[0] && s.addresses[0]) {
                if (client_addresses.empty())
                    client_addresses = c.addresses;
                return client_addresses == c.addresses;
            }
            std::this_thread::sleep_for(20ms);
        }
        std::fprintf(stderr, "travel peer discovery timed out: %s\n", err);
        return false;
    }

    // Each end moves datagrams between its local app and its own tsnet node.
    // Only tsnet transports bytes between ends. During downtime drain and drop
    // local traffic so the socket buffers cannot replay it after the restart.
    void pump(End& e, const char* destination, bool online) {
        char buf[65536], sender[128], err[512]{};
        for (int i = 0; i < 32; ++i) {
            sockaddr_in from{};
            socklen_t len = sizeof from;
            const auto n = recvfrom(e.fd, buf, sizeof buf, MSG_DONTWAIT, reinterpret_cast<sockaddr*>(&from), &len);
            if (n < 0)
                break;
            if (!online || from.sin_addr.s_addr != htonl(INADDR_LOOPBACK))
                continue;
            if (&e == &client)
                e.peer = from;
            if (from.sin_port == e.peer.sin_port)
                nts_send_to(e.udp, buf, static_cast<size_t>(n), destination, 100, err, sizeof err);
        }
        if (!online)
            return;
        for (int i = 0; i < 32; ++i) {
            const auto n = nts_recv_from(e.udp, buf, sizeof buf, 1, sender, sizeof sender, err, sizeof err);
            if (n < 0)
                break;
            if (n <= static_cast<long long>(sizeof buf) && e.peer.sin_port)
                sendto(e.fd, buf, static_cast<size_t>(n), MSG_DONTWAIT,
                       reinterpret_cast<const sockaddr*>(&e.peer), sizeof e.peer);
        }
    }

    void run(bool online) {
        quit = false;
        worker = std::thread([this, online] {
            while (!quit) {
                pump(client, "travel-server.tailnet.example:7002", online);
                pump(server, "travel-client.tailnet.example:7002", online);
                if (!online)
                    std::this_thread::sleep_for(1ms);
            }
        });
    }
};

TailnetBridge* bridge_start(unsigned short server_port) {
    if (!server_port)
        return nullptr;
    auto b = std::make_unique<TailnetBridge>();
    auto path = (fs::temp_directory_path() / "nexus-travel-XXXXXX").string();
    if (!mkdtemp(path.data()))
        return nullptr;
    b->root = path;
    char err[512]{};
    if (nts_test_control_start(0, nullptr, b->control, sizeof b->control, err, sizeof err) != 0) {
        std::fprintf(stderr, "travel control start: %s\n", err);
        return nullptr;
    }
    b->owns_control = true;
    if (std::string(b->control).rfind("http://127.0.0.1:", 0) != 0 ||
        !b->server.bind_local(server_port) || !b->client.bind_local(0) ||
        !b->open_node(b->server, "travel-server") || !b->open_client())
        return nullptr;
    b->run(true);
    return b.release();
}

unsigned short bridge_port(TailnetBridge* b) {
    sockaddr_in addr{};
    socklen_t len = sizeof addr;
    if (!b || getsockname(b->client.fd, reinterpret_cast<sockaddr*>(&addr), &len) != 0)
        return 0;
    return ntohs(addr.sin_port);
}

bool bridge_down(TailnetBridge* b) {
    if (!b || b->client.node <= 0)
        return false;
    b->join();
    b->run(false);
    return b->client.close_node();
}

bool bridge_up(TailnetBridge* b) {
    if (!b || b->client.node != 0 || !b->open_client())
        return false;
    b->join();
    b->run(true);
    return true;
}

void bridge_destroy(TailnetBridge* b) {
    delete b;
}
} // namespace travel

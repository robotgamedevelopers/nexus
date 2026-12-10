#pragma once

// The game MCP server's socket loop: one library thread, bound to 127.0.0.1 on an ephemeral port, serving
// McpCore::handle one request at a time (so a session's tool callbacks never run concurrently). A peer whose address
// is not 127.0.0.1 is closed unread. Stop wakes the loop through a pipe and joins it.

#include "mcp_core.h"

#include <atomic>
#include <cstdint>
#include <thread>

namespace nexus::embed {

class McpListener {
public:
    McpListener() = default;
    ~McpListener();
    McpListener(const McpListener&) = delete;
    McpListener& operator=(const McpListener&) = delete;

    Status start(McpCore* core); // binds, sets core->set_port, starts the thread
    void stop();
    std::uint16_t port() const { return port_; }

private:
    void run();

    McpCore* core_ = nullptr;
    int listen_fd_ = -1;
    int wake_[2] = {-1, -1};
    std::uint16_t port_ = 0;
    std::thread thread_;
    std::atomic<bool> stopping_{false};
};

} // namespace nexus::embed

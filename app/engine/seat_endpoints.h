// nexus engine, layer A1 (Row 1.3): non-blocking per-seat MCP transport endpoints.
// Every driver session (and child worker session, is_child=true) receives its own server-bound
// endpoint mapped on the server to (ai_name, session_id, is_child). Zero blocking waits on the loop.
#pragma once

#include "app/broker/mcp_server.h"
#include "app/drivers/sessions.h"
#include "app/engine/async_jobs.h"
#include "core/platform/platform.h"

#include <cstddef>
#include <cstdint>
#include <deque>
#include <functional>
#include <map>
#include <memory>
#include <mutex>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace nexus::app::engine {

class UnifiedServerEngine;
class PlatformWallEnforcer;

struct DriverSeatIdentity {
    std::string ai_name;
    std::string session_id;
    bool is_child = false;
};

class SeatEndpointManager {
public:
    // Each constant below is a memory- and fd-safety bound on what one peer can hold,
    // not a work cap, derived from what one honest harness and its subagents need:
    static constexpr std::size_t kMaxClientsPerEndpoint = 64u;
    static constexpr std::size_t kTxBackpressureStopReadBytes = 4u * 1024u * 1024u;
    static constexpr std::size_t kMaxClientTxBufBytes = 16u * 1024u * 1024u;
    static constexpr std::size_t kMaxSeatRpcLineBytes = 4u * 1024u * 1024u;
    static constexpr std::size_t kMaxLinesPerClientPump = 64u;
    static constexpr std::uint64_t kPartialLineIdleTimeoutMs = 60000ULL;

    SeatEndpointManager(UnifiedServerEngine& engine,
                        std::string state_dir,
                        const PlatformWallEnforcer* wall_enforcer,
                        bool synthetic_transport_only,
                        bool force_synthetic_dial_fd = false);
    ~SeatEndpointManager();

    SeatEndpointManager(const SeatEndpointManager&) = delete;
    SeatEndpointManager& operator=(const SeatEndpointManager&) = delete;

    [[nodiscard]] drivers::Status acquire(const drivers::SessionConfig& cfg,
                                          bool admin,
                                          bool is_child,
                                          drivers::DriverSessionManager::SeatMcpBinding& out);

    void release(const std::string& session_id, bool is_child);
    void shutdown();

    // Non-blocking single-pass service of all active listening sockets, dial_fd pairs, and open client streams.
    std::size_t pump_nonblocking();

    // Bounded I/O wakeup check across open seat listeners, dial_fd pairs, and client streams.
    bool wait_for_io(int timeout_ms);

    [[nodiscard]] bool has_open_endpoints() const noexcept { return !endpoints_.empty(); }
    [[nodiscard]] std::size_t open_endpoint_count() const noexcept { return endpoints_.size(); }
    [[nodiscard]] std::size_t active_client_count(const std::string& session_id, bool is_child) const;
    [[nodiscard]] std::size_t pending_client_tx_bytes(const std::string& session_id,
                                                      bool is_child,
                                                      std::size_t client_index = 0) const;

    // Deterministic unit-test entry point (zero OS sockets): dispatches one JSON-RPC 2.0 MCP line over
    // the transport-bound per-seat endpoint for (session_id, is_child), using its real AsyncConnectionTag.
    [[nodiscard]] std::string send_virtual_request(const std::string& session_id,
                                                   bool is_child,
                                                   std::string_view request_json,
                                                   broker::McpServer::Reply on_reply = {});

private:
    using EndpointKey = std::pair<std::string, bool>; // (session_id, is_child)

    struct DeferredQueue {
        std::mutex mu;
        std::deque<std::pair<std::uint64_t, std::string>> items;
    };

    struct ClientStream {
        int fd = -1;
        std::uint64_t conn_id = 0;
        AsyncConnectionTag tag{};
        std::string rx_buf;
        std::size_t rx_off = 0;
        std::string tx_buf;
        std::size_t tx_off = 0;
        bool has_partial_line = false;
        std::uint64_t partial_line_since_ms = 0;
        bool peer_eof = false;
        bool peer_err = false;
    };

    struct EndpointRecord {
        std::uint64_t endpoint_id = 0;
        std::string ai_name;
        std::string session_id;
        bool is_child = false;
        std::string credential;
        std::string config_dir;
        std::string claude_config_path;
        std::string socket_path;
        int listen_fd = -1;
        int server_dial_fd = -1;
        std::uint64_t virtual_conn_id = 0;
        AsyncConnectionTag virtual_tag{};
        std::vector<ClientStream> clients;
    };

    void close_endpoint_record(EndpointRecord& ep);
    [[nodiscard]] std::string choose_socket_dir(const std::string& ai_name, std::string& out_error) const;

    UnifiedServerEngine& engine_;
    std::string state_dir_;
    const PlatformWallEnforcer* wall_enforcer_ = nullptr;
    bool synthetic_only_ = false;
    bool force_synthetic_dial_fd_ = false;
    bool closed_ = false;
    std::uint64_t next_endpoint_id_ = 0;
    std::uint64_t next_conn_seq_ = 0;
    std::map<EndpointKey, EndpointRecord> endpoints_;
    std::shared_ptr<DeferredQueue> deferred_inbox_;
};

}  // namespace nexus::app::engine

// nexus engine, layer A1 (Row 1.3): non-blocking per-seat MCP transport endpoints.
// Every driver session (and child worker session, is_child=true) receives its own server-bound
// endpoint mapped on the server to (ai_name, session_id, is_child). Zero blocking waits on the loop.
#pragma once

#include "app/broker/mcp_server.h"
#include "app/drivers/sessions.h"
#include "app/engine/async_jobs.h"
#include "app/engine/seat_closer.h"
#include "app/engine/seat_streams.h"
#include "core/platform/platform.h"

#include <atomic>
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
    // The only count limit nexus has is 1,024 children: a harness and each of its children may hold one connection
    // to the seat's endpoint at once (Antigravity's sub-agents each open their own), so the fd bound is derived from it.
    static constexpr std::size_t kMaxSeatChildren = 1024u;
    static constexpr std::size_t kMaxClientsPerEndpoint = kMaxSeatChildren + 1u;
    // v1.0.80's line limit: start_unix_server(limit=2**20) in drivers/rpc/nexus_rpc/project_tools.py. A longer request
    // is read to its newline and passed over, its first kOversizeLineHeadBytes kept to find its id (v1's HEAD), and
    // answered -32600; the connection stays up (v1's refuse(), after the 2026-12-03 bug that dropped every tool).
    static constexpr std::size_t kMaxSeatRpcLineBytes = 1u << 20;
    static constexpr std::size_t kOversizeLineHeadBytes = 256u;
    // Memory bounds, not work caps, and none that cuts an answer: any single answer is queued whole, however large and
    // however slowly it is read. A connection whose unsent answers reach kTxBackpressureStopReadBytes is not read, and
    // none of its requests run, until it drains. With kEndpointMemoryBudgetBytes held on the endpoint no new request is
    // read (the kernel holds it), and an unfinished one that sends more is passed over and refused (its writer cannot
    // wait); with that much unsent no request is run until peers read, or are closed for not reading. Only answers that
    // come later, to a connection with kMaxClientTxBufBytes already queued behind the one it is reading, are replaced by
    // their error.
    static constexpr std::size_t kTxBackpressureStopReadBytes = 4u * 1024u * 1024u;
    static constexpr std::size_t kMaxClientTxBufBytes = 16u * 1024u * 1024u;
    static constexpr std::size_t kEndpointMemoryBudgetBytes = 4u * kMaxClientTxBufBytes;
    // An answer this small always goes through, past either bound, as an error line would: replacing it would report
    // a call that already ran (a bus send, a write) as failed, and the harness might run it again.
    static constexpr std::size_t kAlwaysQueuedAnswerBytes = 4096u;
    // While the endpoint is at its budget, a connection with more than this unsent has no more of its buffered requests
    // run until it reads: small answers and error lines go past the bounds, so this is what bounds them (a peer that
    // never reads, sending tiny requests, holds at most this plus one answer per connection beyond the budget).
    static constexpr std::size_t kAtBudgetDispatchStopBytes = 64u * 1024u;
    // Seat accept ids live at and above this. An id in this range with no accept record is a child.
    static constexpr std::uint64_t kSeatConnIdBase = 1ULL << 48;
    // Descriptors: the server raises its soft open-file limit to the hard one at start, keeps this many free (a
    // connection that would take one of them is closed at once), and after accept fails for want of descriptors
    // stops polling that listener for kAcceptPauseMs of loop time instead of spinning on it.
    // 512 of them for what one message may bring: with no room to install it, macOS drops it inside recvmsg, on the loop.
    static constexpr std::uint64_t kFdReserve = 64u + 512u;
    // A connection is turned away while one message's worth more is free: those there are can still be read then.
    static constexpr std::uint64_t kFdAcceptMore = 512u;
    static constexpr std::uint64_t kAcceptPauseMs = 100u;
    // Fairness within one pass of the loop (the rest are served on the next), not a limit.
    static constexpr std::size_t kMaxLinesPerClientPump = 64u;
    // And over every connection of every endpoint: a pass runs at most this many requests, and starts no other once it
    // has taken kMaxPassMs, so no seat keeps the loop from the others (in v1 each AI's calls ran in its own driver).
    static constexpr std::size_t kMaxRequestsPerPass = 64u;
    static constexpr std::uint64_t kMaxPassMs = 10u;
    // A peer with answers waiting that takes none of them for this long (counted only while the loop runs: a gap
    // between passes counts at most kMaxCountedPumpGapMs, so a suspended process or a sleeping laptop is not a stall)
    // has stopped reading altogether, and only then is its connection closed. There is no timer on an unfinished
    // request line: v1 has none, and the line limit bounds its memory.
    static constexpr std::uint64_t kStalledReaderMs = 120000ULL;
    static constexpr std::uint64_t kMaxCountedPumpGapMs = 1000ULL;
    // A connection whose peer has gone altogether waits this long (loop time) for its calls still running, then is
    // closed and they are cancelled: a call with no deadline must not hold it forever. One whose peer only ended its
    // own stream is waited for without end, as v1's answer_each does.
    static constexpr std::uint64_t kEndOfStreamWaitMs = 120000ULL;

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

    // The engine loop's one idle wait while seat endpoints are open: a single bounded poll over the seat listeners,
    // dial_fd pairs and client streams, and over `loop_fds` (the loop's own sources: its L6 connection and the async
    // coordinator's wakeup handle), so a message on any of them ends the wait at once. True when one is ready.
    bool wait_for_io(int timeout_ms, const std::vector<int>& loop_fds = {});

    [[nodiscard]] bool has_open_endpoints() const noexcept { return !endpoints_.empty(); }
    [[nodiscard]] std::size_t open_endpoint_count() const noexcept { return endpoints_.size(); }
    [[nodiscard]] std::size_t active_client_count(const std::string& session_id, bool is_child) const;
    [[nodiscard]] std::size_t pending_client_tx_bytes(const std::string& session_id,
                                                      bool is_child,
                                                      std::size_t client_index = 0) const;
    // Descriptors a seat passed that its lane has not closed yet.
    [[nodiscard]] std::size_t passed_closing(const std::string& session_id, bool is_child) const;
    // Unread request bytes and unsent answer bytes the endpoint holds across its connections (its budget's measure).
    [[nodiscard]] std::size_t endpoint_held_bytes(const std::string& session_id, bool is_child) const;
    // Tests only: a smaller budget, so a test can reach it with a few connections.
    void set_endpoint_memory_budget_for_test(std::size_t bytes) noexcept;
    [[nodiscard]] std::size_t endpoint_memory_budget() const noexcept { return endpoint_budget_bytes_; }
    // Tests only: the open-file limit and reserve the accept path judges by (the real limit is read at start).
    void set_fd_limit_for_test(std::uint64_t soft_limit, std::uint64_t reserve, std::uint64_t accept_more = kFdAcceptMore) noexcept {
        fd_soft_limit_ = soft_limit;
        fd_reserve_ = reserve;
        fd_accept_more_ = accept_more;
    }
    [[nodiscard]] std::uint64_t fd_soft_limit() const noexcept { return fd_soft_limit_; }

    // Deterministic unit-test entry point (zero OS sockets): dispatches one JSON-RPC 2.0 MCP line over
    // the transport-bound per-seat endpoint for (session_id, is_child), using its real AsyncConnectionTag.
    [[nodiscard]] std::string send_virtual_request(const std::string& session_id,
                                                   bool is_child,
                                                   std::string_view request_json,
                                                   broker::McpServer::Reply on_reply = {});

private:
    using EndpointKey = std::pair<std::string, bool>; // (session_id, is_child)

    struct DeferredItem {
        std::uint64_t conn_id = 0;
        std::string payload;  // the answer, or "" for a call dropped unanswered
        bool closes_call = false;  // it ends one of the connection's open calls
        std::size_t request_bytes = 0;  // that call's request, counted against the budget until now
    };
    struct DeferredQueue {
        std::mutex mu;
        std::deque<DeferredItem> items;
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
        SeatStreams streams{SeatStreamLimits{}};  // its connections (ids are engine async connection ids)
        std::uint64_t accept_paused_until_ms = 0;  // after accept ran out of descriptors
#if !defined(_WIN32)
        std::shared_ptr<SeatCloser> closer;  // the AI's lane: every descriptor it had a hand in is closed there
#endif
        bool released = false;  // during a pass: no request of it runs any more, and it is closed when the pass ends
    };

    class SocketHost;
    friend class SocketHost;
    [[nodiscard]] SeatStreamLimits stream_limits() const noexcept;
    void close_stream(EndpointRecord& ep, SeatStream& s);
    void hand_own(EndpointRecord& ep, int fd);
    void hand_passed(EndpointRecord& ep, const std::vector<int>& fds);
    // The loop's time for what is queued in the sockets it hands to be closed: kMaxPassMs in an endpoint's pass, this for
    // all of an endpoint's when it is closed.
    static constexpr int kMaxTakeAtCloseMs = 100;
    std::chrono::steady_clock::duration take_left_{};
    // The descriptors this process keeps back for itself.
    bool past_reserve(int fd, std::uint64_t more = 0) const {
        return fd_soft_limit_ != 0 && static_cast<std::uint64_t>(fd) + fd_reserve_ + more >= fd_soft_limit_;
    }
    bool has_room() const;  // whether the lowest free descriptor is not one of those
#if !defined(_WIN32)
    // How many more descriptors queued in an AI's sockets may wait to be closed on its lane.
    static std::size_t may_take(const EndpointRecord& ep) {
        constexpr std::size_t kMost = 4096u;
        const std::size_t own = ep.closer->own();
        return own < kMost ? kMost - own : 0u;
    }
    // Whether an AI's connections are read now: a message may bring descriptors.
    bool may_read(const EndpointRecord& ep) const {
        return ep.closer->passed() == 0 && ep.closer->own() < kMaxClientsPerEndpoint && has_room();
    }
    // Whether the endpoint takes another connection now: not while one passed is being closed, nor with as many closes
    // waiting as it may have connections, so what an AI can pile up behind a close that waits is bounded.
    static bool may_accept(const EndpointRecord& ep) {
        return ep.closer->passed() == 0 && ep.closer->own() < kMaxClientsPerEndpoint;
    }
#endif

    void close_endpoint_record(EndpointRecord& ep);
    std::size_t pump_pass();
    [[nodiscard]] std::string choose_socket_dir(const std::string& ai_name, std::string& out_error) const;

    UnifiedServerEngine& engine_;
    std::string state_dir_;
    const PlatformWallEnforcer* wall_enforcer_ = nullptr;
    bool synthetic_only_ = false;
    bool force_synthetic_dial_fd_ = false;
    bool closed_ = false;
    std::uint64_t next_endpoint_id_ = 0;
    std::uint64_t next_conn_seq_ = 0;
    std::uint64_t last_pump_ms_ = 0;
    std::size_t endpoint_budget_bytes_ = kEndpointMemoryBudgetBytes;
    std::uint64_t fd_soft_limit_ = 0;  // 0: unknown (no reserve is kept)
    std::uint64_t fd_reserve_ = kFdReserve;
    std::uint64_t fd_accept_more_ = kFdAcceptMore;
    bool pumped_once_ = false;
    std::map<EndpointKey, EndpointRecord> endpoints_;
#if !defined(_WIN32)
    std::map<std::string, std::shared_ptr<SeatCloser>> closers_;  // by AI
#endif
    // A request can come back to the loop (nexus_game_call ticks the bus, which pumps the endpoints and may stop a
    // driver). While a pass runs, a nested one does nothing, and an endpoint released is set aside here, where the pass
    // can still hold it, and closed when the pass ends.
    bool pumping_ = false;
    std::vector<std::map<EndpointKey, EndpointRecord>::node_type> set_aside_;
    EndpointKey pass_from_;  // the endpoint served first in the next pass
    std::shared_ptr<DeferredQueue> deferred_inbox_;
};

}  // namespace nexus::app::engine

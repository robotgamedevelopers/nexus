// nexus engine, row 1.3: the connections of one seat MCP endpoint, as buffers and the steps that move them.
//
// SeatEndpointManager owns the sockets; this owns what is read from them and what waits to be sent, and decides
// every step by the same arithmetic at any size: a request line limit (v1.0.80's 1 MiB in production), the head kept
// of a line passed over, the endpoint's memory budget with its backpressure, a connection's unsent-answer bounds, and
// the stalled-reader close. Its I/O and its requests go through a SeatStreamHost, so the trace walk
// (app/tests/engine_seat_streams_walk.cpp) drives these same objects at a tiny size, step by step, against
// app/engine/models/EngineSeatStreams.tla, with no sockets and no real time.
#pragma once

#include <cstddef>
#include <cstdint>
#include <functional>
#include <string>
#include <string_view>
#include <vector>

namespace nexus::app::engine {

struct SeatStreamLimits {
    std::size_t line_limit = 0;    // a longer request line is passed over and refused
    std::size_t head_bytes = 0;    // kept of a line passed over, to find its id
    std::size_t stop_read_tx = 0;  // a connection with this much unsent is not read until it drains
    std::size_t conn_tx_cap = 0;   // an answer past this much unsent on its connection is replaced by its error
    std::size_t budget = 0;        // held bytes of the whole endpoint (unread requests, unsent answers, kept heads)
    std::size_t read_chunk = 0;    // bytes asked of one recv
    std::size_t compact_at = 0;    // consumed bytes at the front of a buffer before it is compacted
    std::uint64_t stall_ms = 0;    // loop time with answers waiting and none taken before the peer is closed
    std::uint64_t max_gap_ms = 0;  // the most of one gap between passes that counts toward a stall
    std::size_t reads_per_pump = 0;  // recv calls on one connection in one pass (fairness, not a limit)
    std::size_t lines_per_pump = 0;  // requests run for one connection in one pass (fairness, not a limit)
    // An answer no larger than this is always delivered, past either bound, as an error line is: the call ran, and
    // reporting it failed could have the harness run it again.
    std::size_t always_queued_answer = 0;
    // While the endpoint is at its budget, a connection with more than this unsent runs no more of its requests until
    // it reads (small answers and error lines pass the bounds; this is what bounds them).
    std::size_t at_budget_dispatch_stop = 0;
    // Loop time a connection whose stream ended waits for its open calls before it is closed and they are cancelled
    // (a call with no deadline must not hold a gone peer's connection forever).
    std::uint64_t eof_wait_ms = 0;
};

// What one pass of the loop may still run, over every connection of every endpoint it serves: the rest waits for the
// next pass, which starts where this one stopped, so one seat's requests cannot keep the loop from the others.
struct SeatPassBudget {
    static constexpr std::size_t kRequest = 64;  // a request's share; an empty line's is 1

    std::size_t left = 0;
    std::function<bool()> out_of_time;  // asked after each request; may be empty

    [[nodiscard]] bool spent() const noexcept { return left < kRequest; }
    void take(std::size_t units) {
        left -= units < left ? units : left;
        if (units == kRequest && out_of_time && out_of_time()) left = 0;
    }
};

struct SeatStream;

class SeatStreamHost {
public:
    static constexpr long kWouldBlock = -1;
    static constexpr long kError = -2;

    virtual ~SeatStreamHost() = default;
    // >0 bytes read, 0 the end of the peer's stream, kWouldBlock or kError.
    virtual long recv(const SeatStream& s, char* buf, std::size_t cap) = 0;
    // Whether the peer's stream has ended with nothing left to read (a peek: a request waiting is left unread).
    virtual bool at_end(const SeatStream& s) = 0;
    // >=0 bytes the peer's side took (0: none now), or kError.
    virtual long send(const SeatStream& s, const char* buf, std::size_t len) = 0;
    // Runs one request line; returns its answer now, or "" with answer_later set when its answer will come through
    // SeatStreams::answer (with closes_call), or "" alone for a notification.
    virtual std::string dispatch(const SeatStream& s, std::string_view line, bool& answer_later) = 0;
    // The error line (ending in a newline) for an empty line, as v1 answers it; char_at is where json.loads stopped.
    virtual std::string empty_line(std::size_t char_at) = 0;
    // The error line (ending in a newline) for a request passed over: past the line limit, or at the budget.
    virtual std::string refusal_line(std::string_view head, bool over_budget) = 0;
    // The error line (ending in a newline) that stands in for an answer that does not fit.
    virtual std::string too_large_line(std::string_view answer) = 0;
};

struct SeatStream {
    enum class Closed { no, peer, stalled, abandoned };

    std::uint64_t id = 0;
    int fd = -1;                  // the owner's, never used here
    std::uint64_t generation = 0;  // the owner's, never used here

    std::string rx;                // bytes read, from rx_off; complete lines end before partial_from
    std::size_t rx_off = 0;
    std::size_t partial_from = 0;  // where the unfinished line starts (rx_off <= partial_from <= rx.size())
    bool skipping = false;         // passing over a request to its newline, to refuse it there
    bool skip_over_budget = false;  // why: the endpoint's budget (else the line limit)
    std::string skip_head;         // that request's first head_bytes
    std::string tx;                // answers not yet taken by the peer, from tx_off
    std::size_t tx_off = 0;
    std::uint64_t stall_ms = 0;    // loop time with answers waiting and none taken
    std::size_t taken = 0;         // bytes the peer took since the last tick
    std::uint64_t eof_wait_ms = 0;  // loop time since the stream ended with calls open
    std::size_t open_calls = 0;     // requests whose answers come later
    std::size_t reserve_each = 0;   // held for each open call: its answer, if small, always goes through
    bool eof = false;              // the peer's stream ended
    Closed err = Closed::no;       // to be closed: its peer failed, stopped reading, or ended with calls left too long

    [[nodiscard]] std::size_t pending_rx() const noexcept { return rx.size() - rx_off; }
    [[nodiscard]] std::size_t pending_tx() const noexcept { return tx.size() - tx_off; }
    [[nodiscard]] std::size_t held() const noexcept {
        return pending_rx() + pending_tx() + skip_head.size() + open_calls * reserve_each;
    }
    [[nodiscard]] bool mid_line() const noexcept { return skipping || rx.size() > partial_from; }
    [[nodiscard]] bool lines_ready() const noexcept { return partial_from > rx_off; }
    // Bytes it holds beyond its unread requests: unsent answers and the room held for its open calls' answers.
    [[nodiscard]] std::size_t owed() const noexcept { return pending_tx() + open_calls * reserve_each; }
};

class SeatStreams {
public:
    enum class Read { read, would_block, held_back, eof, error };
    enum class Line { none, empty, refused, request };

    explicit SeatStreams(SeatStreamLimits limits) : limits_(limits) {}

    [[nodiscard]] const SeatStreamLimits& limits() const noexcept { return limits_; }
    void set_budget(std::size_t bytes) noexcept { limits_.budget = bytes; }
    [[nodiscard]] std::size_t held() const noexcept { return held_; }
    [[nodiscard]] std::size_t size() const noexcept { return streams_.size(); }
    [[nodiscard]] bool empty() const noexcept { return streams_.empty(); }
    [[nodiscard]] SeatStream& at(std::size_t i) { return streams_[i]; }
    [[nodiscard]] const SeatStream& at(std::size_t i) const { return streams_[i]; }
    [[nodiscard]] SeatStream* find(std::uint64_t id);

    SeatStream& add(std::uint64_t id, int fd, std::uint64_t generation);
    SeatStream remove(std::size_t i);

    // The steps, each on connection i. The loop's pass (pump) is these in order on every connection.
    std::size_t flush(SeatStreamHost& host, std::size_t i);
    Read read_once(SeatStreamHost& host, std::size_t i);
    Line dispatch_one(SeatStreamHost& host, std::size_t i);
    void tick(std::size_t i, std::uint64_t gap_ms);
    [[nodiscard]] bool closable(std::size_t i) const;
    // A later answer for connection `id` (dropped when it has closed).
    // closes_call: this ends one of its open calls (an answer, or "" when the call was dropped unanswered).
    void answer(SeatStreamHost& host, std::uint64_t id, std::string_view payload, bool closes_call);

    // Whether connection i would be read now (for the loop's poll), and whether it has requests ready to run.
    [[nodiscard]] bool wants_read(std::size_t i) const;
    [[nodiscard]] bool can_dispatch(std::size_t i) const;

    // One pass of the loop: every connection flushed and read, ready requests run while `budget` lasts, then every
    // connection flushed and ticked; the ones to close are moved into `closed` for the owner to close. Returns how
    // much moved. A request the host runs must not change this object: the owner keeps its loop from re-entering here.
    std::size_t pump(SeatStreamHost& host, std::uint64_t gap_ms, SeatPassBudget& budget,
                     std::vector<SeatStream>& closed);

private:
    void queue_owed(SeatStream& s, const std::string& line);
    void queue_answer(SeatStreamHost& host, SeatStream& s, std::size_t held_now, std::string_view payload);
    void begin_skip(SeatStream& s, bool over_budget);
    void finish_skip(SeatStreamHost& host, SeatStream& s);
    void ingest(SeatStreamHost& host, SeatStream& s, const char* p, std::size_t n);
    void compact_rx(SeatStream& s) const;
    void compact_tx(SeatStream& s) const;
    void recount(std::size_t before, const SeatStream& s) noexcept { held_ = held_ - before + s.held(); }

    SeatStreamLimits limits_;
    std::vector<SeatStream> streams_;
    std::size_t held_ = 0;
    std::size_t run_from_ = 0;  // the connection whose requests run first in the next pass
    std::vector<char> chunk_;
};

}  // namespace nexus::app::engine

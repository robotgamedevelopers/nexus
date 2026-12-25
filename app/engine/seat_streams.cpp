#include "app/engine/seat_streams.h"

#include <algorithm>
#include <cstring>

namespace nexus::app::engine {

namespace {

// Drops consumed bytes from the front of a buffer once there are `compact_at` of them and they are half of it (so a
// buffer of any size moves each byte once or so, however small the pieces it is taken in), and gives back
// the memory of one that emptied, so a connection that once held a large answer does not keep its capacity.
void compact_buffer(std::string& buf, std::size_t& off, std::size_t compact_at) {
    if (off >= buf.size()) {
        if (buf.capacity() > compact_at && buf.capacity() > 64u * 1024u) {
            std::string().swap(buf);
        } else {
            buf.clear();
        }
        off = 0;
        return;
    }
    if (off >= compact_at && off >= buf.size() - off) {
        buf.erase(0, off);
        off = 0;
        if (buf.capacity() > 2u * buf.size() + 64u * 1024u) buf.shrink_to_fit();
    }
}

}  // namespace

SeatStream* SeatStreams::find(std::uint64_t id) {
    for (auto& s : streams_) {
        if (s.id == id) return &s;
    }
    return nullptr;
}

SeatStream& SeatStreams::add(std::uint64_t id, int fd, std::uint64_t generation) {
    SeatStream s;
    s.id = id;
    s.fd = fd;
    s.generation = generation;
    s.reserve_each = limits_.always_queued_answer;
    streams_.push_back(std::move(s));
    return streams_.back();
}

SeatStream SeatStreams::remove(std::size_t i) {
    SeatStream out = std::move(streams_[i]);
    held_ -= std::min(held_, out.held());
    unsent_ -= std::min(unsent_, out.pending_tx());
    streams_.erase(streams_.begin() + static_cast<std::ptrdiff_t>(i));
    return out;
}

void SeatStreams::compact_rx(SeatStream& s) const {
    const std::size_t old_off = s.rx_off;
    compact_buffer(s.rx, s.rx_off, limits_.compact_at);
    if (s.rx_off == 0 && old_off != 0) {
        s.partial_from = s.partial_from >= old_off ? s.partial_from - old_off : 0u;
    }
    if (s.partial_from > s.rx.size()) s.partial_from = s.rx.size();
}

void SeatStreams::compact_tx(SeatStream& s) const {
    const std::size_t old_off = s.tx_off;
    compact_buffer(s.tx, s.tx_off, limits_.compact_at);
    if (s.tx.empty()) {
        s.tx_first_end = 0;
    } else if (s.tx_off == 0 && old_off != 0) {
        s.tx_first_end -= old_off;
    }
}

// After an answer was appended: when nothing was unsent before it, it is the one now being sent.
void SeatStreams::appended(SeatStream& s, std::size_t pending_before) noexcept {
    if (pending_before == 0u) s.tx_first_end = s.tx.size();
}

void SeatStreams::queue_owed(SeatStream& s, const std::string& line) {
    // An error line nexus owes the peer (a refusal, or the stand-in for an answer that does not fit) is always queued:
    // it is a few hundred bytes, one per request read, and reading stops while the peer is behind.
    const std::size_t pending = s.pending_tx();
    compact_tx(s);
    s.tx.append(line);
    appended(s, pending);
}

void SeatStreams::queue_answer(SeatStreamHost& host, SeatStream& s, std::string_view payload) {
    if (payload.empty()) return;
    const std::size_t add_nl = payload.back() != '\n' ? 1u : 0u;
    const std::size_t need = payload.size() + add_nl;
    if (need <= limits_.always_queued_answer || s.backlog() < limits_.conn_tx_cap) {
        const std::size_t pending = s.pending_tx();
        compact_tx(s);
        s.tx.append(payload.data(), payload.size());
        if (add_nl != 0u) s.tx.push_back('\n');
        appended(s, pending);
        return;
    }
    queue_owed(s, host.too_large_line(payload));
}

void SeatStreams::begin_skip(SeatStream& s, bool over_budget) {
    const std::size_t len = s.rx.size() - s.partial_from;
    s.skip_head.assign(s.rx, s.partial_from, std::min(len, limits_.head_bytes));
    s.rx.resize(s.partial_from);
    if (s.rx.capacity() > 2u * s.rx.size() + 64u * 1024u) s.rx.shrink_to_fit();
    s.skipping = true;
    s.skip_over_budget = over_budget;
}

void SeatStreams::finish_skip(SeatStreamHost& host, SeatStream& s) {
    queue_owed(s, host.refusal_line(s.skip_head, s.skip_over_budget));
    s.skipping = false;
    s.skip_over_budget = false;
    std::string().swap(s.skip_head);
}

void SeatStreams::ingest(SeatStreamHost& host, SeatStream& s, const char* p, std::size_t n) {
    while (n > 0) {
        if (s.skipping) {
            const void* nl = std::memchr(p, '\n', n);
            const std::size_t upto = nl == nullptr ? n : static_cast<std::size_t>(static_cast<const char*>(nl) - p);
            if (s.skip_head.size() < limits_.head_bytes) {  // a head begun short is topped up, for the id
                s.skip_head.append(p, std::min(upto, limits_.head_bytes - s.skip_head.size()));
            }
            if (nl == nullptr) return;
            const std::size_t used = upto + 1u;
            finish_skip(host, s);
            p += used;
            n -= used;
            continue;
        }
        const std::size_t old_size = s.rx.size();
        s.rx.append(p, n);
        for (std::size_t i = s.rx.size(); i > old_size; --i) {  // the last newline among the new bytes
            if (s.rx[i - 1u] == '\n') {
                s.partial_from = i;
                break;
            }
        }
        if (s.rx.size() - s.partial_from > limits_.line_limit) begin_skip(s, /*over_budget=*/false);
        return;
    }
}

std::size_t SeatStreams::flush(SeatStreamHost& host, std::size_t i) {
    SeatStream& s = streams_[i];
    if (s.err != SeatStream::Closed::no) return 0;
    const Counted before = counted(s);
    std::size_t sent = 0;
    while (s.pending_tx() > 0) {
        const long r = host.send(s, s.tx.data() + s.tx_off, s.pending_tx());
        if (r == SeatStreamHost::kError || r < 0) {
            s.err = SeatStream::Closed::peer;
            break;
        }
        if (r == 0) break;
        s.tx_off += static_cast<std::size_t>(r);
        sent += static_cast<std::size_t>(r);
    }
    if (sent > 0) {  // a flush that sent nothing changes nothing
        // Every answer is one line: the one now being sent ends at the next newline.
        while (s.pending_tx() > 0 && s.tx_first_end <= s.tx_off) {
            const std::size_t nl = s.tx.find('\n', s.tx_first_end);
            s.tx_first_end = nl == std::string::npos ? s.tx.size() : nl + 1u;
        }
        compact_tx(s);
    }
    s.taken += sent;
    recount(before, s);
    return sent;
}

bool SeatStreams::wants_read(std::size_t i) const {
    const SeatStream& s = streams_[i];
    if (s.eof || s.err != SeatStream::Closed::no) return false;
    if (s.pending_tx() >= limits_.stop_read_tx) return false;  // the peer is behind: read it later
    const bool mid = s.mid_line();
    // Complete lines already buffered, a line's worth: they run first.
    if (!mid && s.lines_ready() && s.pending_rx() >= limits_.line_limit) return false;
    // Backpressure at the budget: a new request waits in the kernel. An unfinished one cannot wait (its writer is
    // blocked on it), so it is read on, and passed over and refused if more of it comes, unless its connection is
    // behind (each refusal is an error line owed): then it waits for its peer to read, or for the stalled-reader close.
    if (held_ >= limits_.budget && (!mid || s.owed() > limits_.at_budget_dispatch_stop)) return false;
    return true;
}

bool SeatStreams::can_dispatch(std::size_t i) const {
    const SeatStream& s = streams_[i];
    if (s.err != SeatStream::Closed::no || s.pending_tx() >= limits_.stop_read_tx || !s.lines_ready()) return false;
    // With the budget's worth unsent, nothing runs until peers read or are closed for not reading: every answer is
    // kept whole, so what may add one waits.
    if (unsent_ >= limits_.budget) return false;
    // At the budget, a connection that is behind runs no more until it reads.
    return !(held_ >= limits_.budget && s.owed() > limits_.at_budget_dispatch_stop);
}

SeatStreams::Read SeatStreams::read_once(SeatStreamHost& host, std::size_t i) {
    SeatStream& s = streams_[i];
    long n = 0;
    if (!wants_read(i)) {
        // Not read now (behind, or at the budget), but the end of its stream is still seen: a peek, which leaves a
        // waiting request in the kernel. Otherwise a connection whose peer has gone could wait on the budget forever.
        if (s.eof || s.err != SeatStream::Closed::no || !host.at_end(s)) return Read::held_back;
    } else {
        if (chunk_.size() < limits_.read_chunk) chunk_.resize(limits_.read_chunk);
        n = host.recv(s, chunk_.data(), limits_.read_chunk);
    }
    if (n == SeatStreamHost::kWouldBlock) return Read::would_block;
    const Counted before = counted(s);
    if (n < 0) {
        s.err = SeatStream::Closed::peer;
        return Read::error;
    }
    compact_rx(s);
    if (n == 0) {
        s.eof = true;
        // As v1 (next_line): a last line with no newline is still a request, and one passed over is refused.
        if (s.skipping) {
            finish_skip(host, s);
        } else if (s.rx.size() > s.partial_from) {
            s.rx.push_back('\n');
            s.partial_from = s.rx.size();
        }
        recount(before, s);
        return Read::eof;
    }
    // More of an unfinished request while the endpoint is at its budget: pass over it (its bytes are given back).
    if (!s.skipping && s.rx.size() > s.partial_from && held_ >= limits_.budget) begin_skip(s, /*over_budget=*/true);
    ingest(host, s, chunk_.data(), static_cast<std::size_t>(n));
    recount(before, s);
    return Read::read;
}

SeatStreams::Line SeatStreams::dispatch_one(SeatStreamHost& host, std::size_t i) {
    if (!can_dispatch(i)) return Line::none;
    SeatStream& s = streams_[i];
    const Counted before = counted(s);
    const std::size_t start = s.rx_off;
    const std::size_t nl = s.rx.find('\n', start);  // before partial_from, since lines_ready()
    std::size_t end = nl;
    if (end > start && s.rx[end - 1u] == '\r') --end;
    const std::size_t len = end - start;
    s.rx_off = nl + 1u;
    Line kind = Line::request;
    if (len == 0) {
        // As v1: json.loads of a bare newline fails, and it is answered -32700 (char 1, or 2 after a "\r").
        queue_owed(s, host.empty_line(nl - start + 1u));
        kind = Line::empty;
    } else if (nl - start > limits_.line_limit) {  // measured to the newline, a \r before it included, as v1
        // A line finished in the same read that took it past the limit: refused as one passed over.
        queue_owed(s, host.refusal_line(std::string_view(s.rx).substr(start, std::min(len, limits_.head_bytes)),
                                        /*over_budget=*/false));
        kind = Line::refused;
    } else {
        bool answer_later = false;
        const std::string answer = host.dispatch(s, std::string_view(s.rx).substr(start, len), answer_later);
        if (answer_later) {  // the request, and its answer's room, are held until it comes
            ++s.open_calls;
            s.open_bytes += len;
        }
        queue_answer(host, s, answer);
    }
    compact_rx(s);
    recount(before, s);
    return kind;
}

void SeatStreams::tick(SeatStreamHost& host, std::size_t i, std::uint64_t gap_ms) {
    SeatStream& s = streams_[i];
    if (s.err != SeatStream::Closed::no) return;
    const std::uint64_t passed = std::min(gap_ms, limits_.max_gap_ms);
    if (s.pending_tx() > 0u && s.taken == 0u) {
        s.stall_ms += passed;
        if (s.stall_ms >= limits_.stall_ms) s.err = SeatStream::Closed::stalled;
    } else {
        s.stall_ms = 0;
    }
    s.taken = 0;
    // The peer has gone and calls are still open: they are waited for, but not forever.
    if (s.err == SeatStream::Closed::no && s.eof && s.open_calls > 0u && host.gone(s)) {
        s.eof_wait_ms += passed;
        if (s.eof_wait_ms >= limits_.eof_wait_ms) s.err = SeatStream::Closed::abandoned;
    }
}

bool SeatStreams::closable(std::size_t i) const {
    const SeatStream& s = streams_[i];
    if (s.err != SeatStream::Closed::no) return true;
    // As v1 (answer_each): at the end of the stream the calls still running finish and are answered first.
    return s.eof && s.pending_tx() == 0u && !s.lines_ready() && s.open_calls == 0u;
}

void SeatStreams::answer(SeatStreamHost& host, std::uint64_t id, std::string_view payload, bool closes_call,
                         std::size_t request_bytes) {
    SeatStream* s = find(id);
    if (s == nullptr) return;
    const Counted before = counted(*s);
    if (closes_call && s->open_calls > 0u) {  // what it held is given back, to its answer
        --s->open_calls;
        s->open_bytes -= std::min(s->open_bytes, request_bytes);
    }
    if (s->err == SeatStream::Closed::no) {
        queue_answer(host, *s, payload);
    }
    recount(before, *s);
}

std::size_t SeatStreams::pump(SeatStreamHost& host, std::uint64_t gap_ms, SeatPassBudget& budget,
                              std::vector<SeatStream>& closed) {
    std::size_t moved = 0;
    for (std::size_t i = 0; i < streams_.size(); ++i) {
        if (flush(host, i) > 0) ++moved;
        for (std::size_t r = 0; r < limits_.reads_per_pump; ++r) {
            const Read res = read_once(host, i);
            if (res == Read::read) {
                ++moved;
                continue;
            }
            if (res == Read::eof || res == Read::error) ++moved;
            break;
        }
    }
    const std::size_t n = streams_.size();
    if (run_from_ >= n) run_from_ = 0;
    for (std::size_t k = 0; k < n && !budget.spent(); ++k) {
        const std::size_t i = (run_from_ + k) % n;
        SeatPassBudget own{limits_.lines_per_pump * SeatPassBudget::kRequest, {}};
        while (!own.spent() && !budget.spent()) {
            const Line res = dispatch_one(host, i);
            if (res == Line::none) break;
            ++moved;
            const std::size_t units = res == Line::empty ? 1u : SeatPassBudget::kRequest;
            own.take(units);
            budget.take(units);
        }
        if (budget.spent()) {
            run_from_ = (i + 1u) % n;
            break;
        }
    }
    for (std::size_t i = 0; i < streams_.size();) {
        if (flush(host, i) > 0) ++moved;
        tick(host, i, gap_ms);
        if (closable(i)) {
            closed.push_back(remove(i));
            ++moved;
        } else {
            ++i;
        }
    }
    return moved;
}

}  // namespace nexus::app::engine

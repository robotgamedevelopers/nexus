// Seeded trace walk binding app/engine/models/EngineSeatStreams.tla to the real nexus::app::engine::SeatStreams (no
// sockets, no real time, no engine): three connections at the model's tiny size (a line limit of 2, a kept head of 2,
// a budget of 6, pipes of 2), peers that write "x", a carriage return or a newline, shut their streams, read their
// answers or never do,
// and requests answered at once, later, small, or too large. Each step is taken on the real objects only when they
// allow it, and the code's own state after it (every buffer, offset and flag, and both pipes) is recorded for TLC.
//
//   engine_seat_streams_walk SEED STEPS OUT.tla [--faulty-partial-shift]
//
// --faulty-partial-shift records one connection's partial_from one too far, so Matches must fail (the walk binds).
#include "app/engine/seat_streams.h"
#include "walk.h"

#include <algorithm>
#include <array>
#include <cstdio>
#include <string>
#include <vector>

namespace engine = nexus::app::engine;

namespace {

constexpr int kConns = 3;
constexpr std::size_t kKernel = 2;  // each pipe holds this many bytes
constexpr int kMaxWrites = 60;
constexpr std::size_t kOwed = 1;    // the error lines nexus owes are this long here
const std::array<std::size_t, 2> kAnswerSizes{{1u, 3u}};

struct Peer {
    std::uint64_t id = 0;
    std::string inq;      // written, not yet read by the server
    int written = 0;
    bool shut = false;
    bool gone = false;    // closed altogether, after its stream ended
    std::size_t outk = 0;  // answer bytes in the pipe to the peer
    bool reads = true;
    std::size_t calls = 0;  // requests whose answers come later
    std::vector<std::size_t> call_bytes;  // the length of each, oldest first
    bool open = true;
    bool waited_on_calls = false;  // its stream ended while calls were open
};

class WalkHost final : public engine::SeatStreamHost {
public:
    explicit WalkHost(std::array<Peer, kConns>& peers) : peers_(peers) {}

    Peer& peer(const engine::SeatStream& s) { return peers_[static_cast<std::size_t>(s.id - 1u)]; }

    long recv(const engine::SeatStream& s, char* buf, std::size_t cap) override {
        Peer& p = peer(s);
        if (p.inq.empty()) return p.shut ? 0 : kWouldBlock;
        const std::size_t n = std::min(cap, p.inq.size());
        p.inq.copy(buf, n);
        p.inq.erase(0, n);
        return static_cast<long>(n);
    }
    bool at_end(const engine::SeatStream& s) override {
        const Peer& p = peer(s);
        return p.inq.empty() && p.shut;
    }
    bool gone(const engine::SeatStream& s) override { return peer(s).gone; }
    long send(const engine::SeatStream& s, const char*, std::size_t len) override {
        Peer& p = peer(s);
        if (p.gone) return kError;
        const std::size_t n = std::min(len, kKernel - p.outk);
        p.outk += n;
        return static_cast<long>(n);
    }
    std::string dispatch(const engine::SeatStream&, std::string_view line, bool& answer_later) override {
        dispatched = true;
        dispatched_bytes = line.size();
        answer_later = next_answer.empty();  // a = 0: its answer comes later
        return next_answer;
    }
    std::string empty_line(std::size_t) override { return std::string(kOwed - 1u, 'e') + "\n"; }
    std::string refusal_line(std::string_view, bool over_budget) override {
        ++(over_budget ? refused_over_budget : refused_past_limit);
        return std::string(kOwed - 1u, 'e') + "\n";
    }
    std::string too_large_line(std::string_view) override { return std::string(kOwed - 1u, 'e') + "\n"; }

    std::string next_answer;
    bool dispatched = false;
    std::size_t dispatched_bytes = 0;
    std::size_t refused_over_budget = 0;  // requests passed over and refused at the budget
    std::size_t refused_past_limit = 0;   // ... and past the line limit (at their newline, or at dispatch)

private:
    std::array<Peer, kConns>& peers_;
};

std::string seq(const std::string& bytes) {
    std::string out = "<<";
    for (std::size_t i = 0; i < bytes.size(); ++i) {
        if (i > 0) out += ", ";
        out += bytes[i] == '\n' ? "\"n\"" : (bytes[i] == '\r' ? "\"r\"" : "\"x\"");
    }
    return out + ">>";
}

const char* err_name(engine::SeatStream::Closed e) {
    switch (e) {
        case engine::SeatStream::Closed::no: return "no";
        case engine::SeatStream::Closed::peer: return "peer";
        case engine::SeatStream::Closed::stalled: return "stalled";
        case engine::SeatStream::Closed::abandoned: return "abandoned";
    }
    return "no";
}

}  // namespace

int main(int argc, char** argv) {
    walk::Args args;
    if (!walk::parse(argc, argv, args)) return 2;
    walk::Random rnd(args.seed);

    engine::SeatStreamLimits lim;
    lim.line_limit = 2;
    lim.head_bytes = 2;
    lim.stop_read_tx = 3;
    lim.conn_tx_cap = 2;
    lim.budget = 9;
    lim.read_chunk = 2;
    lim.compact_at = 2;
    lim.stall_ms = 2;
    lim.max_gap_ms = 1;
    lim.reads_per_pump = 1;
    lim.lines_per_pump = 1;
    lim.always_queued_answer = 2;
    lim.at_budget_dispatch_stop = 1;
    lim.eof_wait_ms = 2;
    engine::SeatStreams streams(lim);

    std::array<Peer, kConns> peers{};
    std::string peer_reads = "<<";
    for (int c = 0; c < kConns; ++c) {
        peers[static_cast<std::size_t>(c)].id = static_cast<std::uint64_t>(c + 1);
        peers[static_cast<std::size_t>(c)].reads = c != kConns - 1;  // the last peer never reads its answers
        streams.add(static_cast<std::uint64_t>(c + 1), -1, 0);
        peer_reads += std::string(c > 0 ? ", " : "") + walk::boolean(peers[static_cast<std::size_t>(c)].reads);
    }
    peer_reads += ">>";
    WalkHost host(peers);

    auto index_of = [&](int c) -> std::size_t {
        for (std::size_t i = 0; i < streams.size(); ++i) {
            if (streams.at(i).id == static_cast<std::uint64_t>(c + 1)) return i;
        }
        return streams.size();
    };

    std::array<std::string, kConns> last_conn;
    std::vector<std::string> records;
    std::size_t completed = 0;  // which open call the last "complete" answered, from 1
    auto emit = [&](const char* op, int c, char b, std::size_t a) {
        std::string open = "<<", calls = "<<", inq = "<<", outk = "<<", shut = "<<", gone = "<<", written = "<<", conn = "<<";
        for (int k = 0; k < kConns; ++k) {
            const Peer& p = peers[static_cast<std::size_t>(k)];
            const std::string sep = k > 0 ? ", " : "";
            open += sep + walk::boolean(p.open);
            {
                const std::size_t ci = index_of(k);
                const std::size_t code_calls = ci < streams.size() ? streams.at(ci).open_calls : 0u;
                const std::size_t code_bytes = ci < streams.size() ? streams.at(ci).open_bytes : 0u;
                std::size_t sum = 0;
                std::string sizes;
                for (const std::size_t n : p.call_bytes) {
                    sum += n;
                    sizes += (sizes.empty() ? "" : ", ") + std::to_string(n);
                }
                if (p.open && (code_calls != p.call_bytes.size() || code_bytes != sum)) {
                    std::fprintf(stderr, "walk: connection %d counts %zu bytes of open calls, the walk %zu\n", k + 1, code_bytes, sum);
                    std::exit(1);
                }
                if (p.open && code_calls != p.calls) {
                    std::fprintf(stderr, "walk: connection %d has %zu open calls, the walk counts %zu\n", k + 1,
                                 code_calls, p.calls);
                    std::exit(1);
                }
                calls += sep + "<<" + sizes + ">>";
            }
            inq += sep + seq(p.inq);
            outk += sep + std::to_string(p.outk);
            shut += sep + walk::boolean(p.shut);
            gone += sep + walk::boolean(p.gone);
            written += sep + std::to_string(p.written);
            const std::size_t i = index_of(k);
            if (i < streams.size()) {
                const engine::SeatStream& s = streams.at(i);
                std::size_t pf = s.partial_from;
                if (args.faulty == "partial-shift" && records.size() == 12u && k == 0) pf += 1u;
                last_conn[static_cast<std::size_t>(k)] =
                    "[rx |-> " + seq(s.rx) + ", off |-> " + std::to_string(s.rx_off) + ", pf |-> " + std::to_string(pf) +
                    ", skip |-> " + walk::boolean(s.skipping) + ", over |-> " + walk::boolean(s.skip_over_budget) +
                    ", head |-> " + seq(s.skip_head) + ", tlen |-> " + std::to_string(s.tx.size()) +
                    ", toff |-> " + std::to_string(s.tx_off) + ", tfirst |-> " + std::to_string(s.tx_first_end) + ", stall |-> " + std::to_string(s.stall_ms) +
                    ", taken |-> " + std::to_string(s.taken) + ", eofWait |-> " + std::to_string(s.eof_wait_ms) +
                    ", eof |-> " + walk::boolean(s.eof) +
                    ", err |-> \"" + err_name(s.err) + "\"]";
            }
            conn += sep + last_conn[static_cast<std::size_t>(k)];
        }
        records.push_back(std::string("[op |-> \"") + op + "\", c |-> " + std::to_string(c + 1) + ", b |-> \"" +
                          (b == '\n' ? "n" : (b == '\r' ? "r" : "x")) + "\", a |-> " + std::to_string(a) + ", j |-> " + std::to_string(completed) + ", open |-> " + open +
                          ">>, calls |-> " + calls + ">>, inq |-> " + inq + ">>, outk |-> " + outk +
                          ">>, shut |-> " + shut + ">>, gone |-> " + gone + ">>, written |-> " + written + ">>, conn |-> " + conn +
                          ">>, held |-> " + std::to_string(streams.held()) + ", unsent |-> " +
                          std::to_string(streams.unsent()) + "]");
    };
    emit("init", 0, 'x', 0);

    // What the walk reached (printed; the key ones are required).
    std::size_t n_deferred = 0, n_shut_with_calls = 0, n_one_of_several = 0;
    std::size_t n_refused_at_dispatch = 0, n_replaced = 0, n_small_past = 0, n_stall_close = 0, n_abandoned = 0,
                n_eof_close_after_calls = 0, n_eof_waited = 0;

    struct Choice {
        int kind;  // 0 write, 1 shut, 2 peer read, 3 flush, 4 read, 5 dispatch, 6 complete, 7 tick, 8 close, 9 gone
        int c;
        unsigned weight;
    };
    // The walk runs until every connection has closed (at least STEPS steps; tlc.cmake checks the count), so it always
    // reaches the ends of streams and the closes.
    for (int step = 0; step < args.steps * 8; ++step) {
        std::vector<Choice> choices;
        for (int c = 0; c < kConns; ++c) {
            Peer& p = peers[static_cast<std::size_t>(c)];
            if (!p.open) continue;
            const std::size_t i = index_of(c);
            const engine::SeatStream& s = streams.at(i);
            if (!p.shut && p.written < kMaxWrites && p.inq.size() < kKernel) choices.push_back({0, c, 8});
            // Each peer ends its stream after its own number of bytes; one with calls open is likelier to then.
            static const int kShutAfter[kConns] = {45, 8, 25};
            if (!p.shut && p.written >= kShutAfter[c]) {
                choices.push_back({1, c, (p.calls > 0 && p.inq.empty()) ? 16u : 2u});
            }
            if (p.shut && !p.gone) choices.push_back({9, c, p.calls > 0 ? 1u : 2u});
            if (p.reads && !p.gone && p.outk > 0) choices.push_back({2, c, 3});
            const bool can_flush = s.err == engine::SeatStream::Closed::no && s.pending_tx() > 0 &&
                                   (p.gone || p.outk < kKernel);
            if (can_flush) choices.push_back({3, c, 4});
            const bool at_end_only = !streams.wants_read(i) && !s.eof &&
                                     s.err == engine::SeatStream::Closed::no && p.inq.empty() && p.shut;
            if ((streams.wants_read(i) && (!p.inq.empty() || p.shut)) || at_end_only) choices.push_back({4, c, 4});
            if (streams.can_dispatch(i)) choices.push_back({5, c, 6});
            if (p.calls > 0) choices.push_back({6, c, 1});
            if (s.err == engine::SeatStream::Closed::no && !can_flush &&
                ((s.pending_tx() > 0 && s.taken == 0) || s.stall_ms > 0 || s.taken > 0 || (s.eof && p.calls > 0 && p.gone))) {
                choices.push_back({7, c, p.gone && p.calls > 0 ? 6u : 2u});
            }
            if (streams.closable(i)) choices.push_back({8, c, 4});
        }
        if (choices.empty()) break;
        unsigned total = 0;
        for (const auto& ch : choices) total += ch.weight;
        unsigned pick = rnd.below(total);
        Choice ch = choices.back();
        for (const auto& x : choices) {
            if (pick < x.weight) {
                ch = x;
                break;
            }
            pick -= x.weight;
        }
        Peer& p = peers[static_cast<std::size_t>(ch.c)];
        const std::size_t i = index_of(ch.c);
        switch (ch.kind) {
            case 0: {
                const unsigned roll = rnd.below(8);
                const char b = roll < 4 ? '\n' : (roll == 4 ? '\r' : 'x');
                p.inq.push_back(b);
                ++p.written;
                emit("write", ch.c, b, 0);
                break;
            }
            case 1:
                if (p.calls > 0) ++n_shut_with_calls;
                p.shut = true;
                emit("shut", ch.c, 'x', 0);
                break;
            case 2:
                p.outk = 0;
                emit("peer_read", ch.c, 'x', 0);
                break;
            case 3:
                (void)streams.flush(host, i);
                emit("flush", ch.c, 'x', 0);
                break;
            case 4: {
                const engine::SeatStreams::Read r = streams.read_once(host, i);
                if (r != engine::SeatStreams::Read::read && r != engine::SeatStreams::Read::eof) {
                    std::fprintf(stderr, "walk: read_once was allowed but did not read\n");
                    return 1;
                }
                emit("read", ch.c, 'x', 0);
                break;
            }
            case 5: {
                const unsigned pa = rnd.below(4);  // half of the requests are answered later
                const std::size_t a = pa < 2u ? 0u : kAnswerSizes[pa - 2u];
                host.next_answer = std::string(a, 'a');
                host.dispatched = false;
                const std::size_t tx_before = streams.at(i).pending_tx();
                const std::size_t past_before = host.refused_past_limit;
                const engine::SeatStreams::Line line = streams.dispatch_one(host, i);
                if (line == engine::SeatStreams::Line::refused) {
                    ++n_refused_at_dispatch;
                    host.refused_past_limit = past_before;  // counted here, not as a skip
                }
                if (line == engine::SeatStreams::Line::request && host.dispatched) {
                    if (a == 0) {
                        ++p.calls;
                        p.call_bytes.push_back(host.dispatched_bytes);
                        ++n_deferred;
                    } else {
                        const std::size_t grew = streams.at(i).pending_tx() - tx_before;
                        if (grew == kOwed && a + 1u != kOwed) ++n_replaced;
                        // Admitted, and the endpoint is now past its budget: only the small-answer rule allows that.
                        if (grew == a + 1u && streams.held() > lim.budget) ++n_small_past;
                    }
                }
                emit("dispatch", ch.c, 'x', a);
                break;
            }
            case 6: {
                const std::size_t a = kAnswerSizes[rnd.below(2)];
                const std::size_t which = rnd.below(static_cast<unsigned>(p.call_bytes.size()));  // in any order
                const std::size_t tx_before = streams.at(i).pending_tx();
                streams.answer(host, p.id, std::string(a, 'a'), /*closes_call=*/true, p.call_bytes[which]);
                p.call_bytes.erase(p.call_bytes.begin() + static_cast<std::ptrdiff_t>(which));
                completed = which + 1u;
                if (!p.call_bytes.empty()) ++n_one_of_several;
                // Only an answer that comes later can find ConnTxCap queued behind the one being sent.
                if (a + 1u != kOwed && streams.at(i).pending_tx() - tx_before == kOwed) ++n_replaced;
                --p.calls;
                emit("complete", ch.c, 'x', a);
                break;
            }
            case 7:
                streams.tick(host, i, 1);
                emit("tick", ch.c, 'x', 0);
                break;
            case 8: {
                const engine::SeatStream gone = streams.remove(i);
                if (gone.err == engine::SeatStream::Closed::stalled) ++n_stall_close;
                if (gone.err == engine::SeatStream::Closed::abandoned) ++n_abandoned;
                if (gone.err == engine::SeatStream::Closed::no && gone.eof && p.waited_on_calls) ++n_eof_close_after_calls;
                p.open = false;
                p.calls = 0;
                p.call_bytes.clear();
                emit("close", ch.c, 'x', 0);
                break;
            }
            case 9:
                p.gone = true;
                emit("gone", ch.c, 'x', 0);
                break;
            default:
                break;
        }
        // An end of stream with calls still open, waiting for them: seen when a stream has eof and calls.
        for (int c = 0; c < kConns; ++c) {
            const Peer& q = peers[static_cast<std::size_t>(c)];
            const std::size_t k = index_of(c);
            if (q.open && k < streams.size() && streams.at(k).eof && q.calls > 0) {
                peers[static_cast<std::size_t>(c)].waited_on_calls = true;
                ++n_eof_waited;
            }
        }
    }

    const std::size_t n_skip_limit = host.refused_past_limit, n_skip_budget = host.refused_over_budget;
    std::fprintf(stderr,
                 "walk: refused past the limit at their newline %zu, at the budget %zu, at dispatch %zu; answers "
                 "replaced %zu, small answers past the budget %zu; stalled closes %zu, abandoned ended streams %zu, "
                 "end-of-stream closes after waiting on calls %zu, steps with an ended stream waiting on calls %zu; "
                 "calls answered later %zu, streams ended with calls open %zu\n",
                 n_skip_limit, n_skip_budget, n_refused_at_dispatch, n_replaced, n_small_past, n_stall_close,
                 n_abandoned, n_eof_close_after_calls, n_eof_waited, n_deferred, n_shut_with_calls);
    if (n_replaced == 0 || n_skip_limit == 0 || n_skip_budget == 0 || n_stall_close == 0 || n_abandoned == 0 ||
        n_eof_close_after_calls == 0 || n_eof_waited == 0 || n_one_of_several == 0) {
        std::fprintf(stderr, "walk: this seed did not reach an answer replaced, a refusal past the limit, one at the budget, a stalled "
                             "close, an ended stream abandoned with its calls, an end-of-stream close after waiting on calls, and an ended "
                             "stream waiting on its calls, and one of several open calls answered; choose another\n");
        return 1;
    }
    return walk::write(args.out, "EngineSeatStreamsTraceData", records, "TracePeerReads == " + peer_reads) ? 0 : 1;
}

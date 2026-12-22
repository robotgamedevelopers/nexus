// Measures what one change to a session's transcript costs (roadmap row 3.7): the bytes written
// to the store's journal and the bytes sent on sync.state to a connected window, for one line
// added and for one token of a growing reply, at transcripts of 10, 1,000 and 100,000 entries.
// It uses only publish_session_projection, ServerSync and WindowSync, so it builds against the
// layout before row 3.7 too, and the two runs compare directly. In-memory store; no real time.
//
//   app_sync_transcript_append_bench [--max N]   sizes 10, 1000, 100000 up to N (default all)
//
// Prints one line per size and change, and "TRANSCRIPT BENCH OK" when every window read back
// what was published.
#include "sync.h"

#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <memory>
#include <string>
#include <vector>

namespace sync_ns = nexus::app::sync;
namespace store_ns = nexus::app::store;

namespace {

class CountingTransport final : public sync_ns::ChannelTransport {
public:
    explicit CountingTransport(sync_ns::ChannelTransport& inner) : inner_(inner) {}
    std::uint64_t state_bytes = 0;
    sync_ns::Status send(const std::string& ch, const void* data, std::size_t size) override {
        if (ch == sync_ns::kChannelState) state_bytes += size;
        return inner_.send(ch, data, size);
    }
    sync_ns::Status receive(const std::string& ch, void* data, std::size_t cap, std::size_t& got) override {
        return inner_.receive(ch, data, cap, got);
    }
    std::uint64_t connection_id() const override { return inner_.connection_id(); }
    void drop_link(const std::string& why) override { inner_.drop_link(why); }

private:
    sync_ns::ChannelTransport& inner_;
};

// Ticks both ends until the window has applied the store's last transaction (bounded).
bool pump(store_ns::Store& store, sync_ns::ServerSync& srv, sync_ns::WindowSync& win) {
    for (int i = 0; i < 100000; ++i) {
        if (!win.tick().is_ok() || !srv.tick().is_ok() || !win.tick().is_ok()) return false;
        if (win.ready() && win.applied_seq() == store.seq()) return true;
    }
    return false;
}

std::string line_text(std::size_t i) {
    char buf[96];
    std::snprintf(buf, sizeof buf, "entry %zu: a line of about eighty bytes, as a short reply or prompt is.", i);
    return buf;
}

sync_ns::SyncedTranscriptEntry entry_at(std::size_t i) {
    sync_ns::SyncedTranscriptEntry e;
    e.turn_id = i / 2 + 1;
    e.kind = (i % 2 == 0) ? sync_ns::SyncedTranscriptKind::Person : sync_ns::SyncedTranscriptKind::Ai;
    e.sealed = true;
    e.text = line_text(i);
    return e;
}

bool same_tail(const sync_ns::WindowSync& win, const sync_ns::SessionProjectionInput& in) {
    std::uint64_t open = 0;
    std::vector<sync_ns::SyncedTranscriptEntry> got;
    if (!sync_ns::read_replicated_session_transcript(win, in.session_id, open, got)) return false;
    const std::size_t want = in.transcript_entries.size() + (in.growing_text.empty() ? 0u : 1u);
    if (got.size() != want || open != in.open_turn_id) return false;
    for (std::size_t i = 0; i < in.transcript_entries.size(); ++i) {
        if (got[i].text != in.transcript_entries[i].text) return false;
    }
    return in.growing_text.empty() || got.back().text == in.growing_text;
}

struct Cost {
    std::uint64_t store_bytes = 0;
    std::uint64_t window_bytes = 0;
};

bool measure(store_ns::Store& store, sync_ns::ServerSync& srv, sync_ns::WindowSync& win, CountingTransport& link,
             const sync_ns::SessionProjectionInput& in, Cost& out) {
    const std::uint64_t log0 = store.log_bytes();
    const std::uint64_t sent0 = link.state_bytes;
    if (!sync_ns::publish_session_projection(store, in).is_ok()) return false;
    out.store_bytes = store.log_bytes() - log0;
    if (!pump(store, srv, win)) return false;
    out.window_bytes = link.state_bytes - sent0;
    return same_tail(win, in);
}

int run(std::size_t n) {
    store_ns::MemFs fs;
    std::unique_ptr<store_ns::Store> store;
    store_ns::OpenOptions opts;
    opts.auto_compact_bytes = 0;  // every byte a commit writes stays in the journal, to be counted
    if (!store_ns::Store::open(fs, "transcript-bench", opts, store).is_ok()) return 1;

    sync_ns::SessionProjectionInput in;
    in.session_id = 7;
    in.driver_alive = true;
    in.transcript_entries.reserve(n + 1);
    for (std::size_t i = 0; i < n; ++i) in.transcript_entries.push_back(entry_at(i));
    if (!sync_ns::publish_session_projection(*store, in).is_ok()) return 1;

    sync_ns::MemoryChannelPair pair;
    CountingTransport link(pair.server_side());
    sync_ns::ServerSync srv(*store, link);
    if (!srv.start().is_ok()) return 1;
    sync_ns::WindowSync win(pair.window_side());
    if (!pump(*store, srv, win) || !same_tail(win, in)) return 1;
    const std::uint64_t connect_bytes = link.state_bytes;

    // One line added (a sealed entry), then a reply that grows by one token, then one more token.
    Cost line, first_token, next_token;
    in.transcript_entries.push_back(entry_at(n));
    if (!measure(*store, srv, win, link, in, line)) return 1;
    in.open_turn_id = n / 2 + 2;
    in.growing_text = "The reply";
    if (!measure(*store, srv, win, link, in, first_token)) return 1;
    in.growing_text += " grows";
    if (!measure(*store, srv, win, link, in, next_token)) return 1;

    std::printf("entries %zu: connect window_bytes %llu\n", n, static_cast<unsigned long long>(connect_bytes));
    std::printf("entries %zu: add one line store_bytes %llu window_bytes %llu\n", n,
                static_cast<unsigned long long>(line.store_bytes), static_cast<unsigned long long>(line.window_bytes));
    std::printf("entries %zu: first token store_bytes %llu window_bytes %llu\n", n,
                static_cast<unsigned long long>(first_token.store_bytes),
                static_cast<unsigned long long>(first_token.window_bytes));
    std::printf("entries %zu: next token store_bytes %llu window_bytes %llu\n", n,
                static_cast<unsigned long long>(next_token.store_bytes),
                static_cast<unsigned long long>(next_token.window_bytes));
    srv.stop();
    return 0;
}

}  // namespace

int main(int argc, char** argv) {
    std::size_t max = 100000;
    for (int i = 1; i + 1 < argc; ++i) {
        if (std::strcmp(argv[i], "--max") == 0) max = static_cast<std::size_t>(std::strtoull(argv[i + 1], nullptr, 10));
    }
    for (const std::size_t n : {std::size_t{10}, std::size_t{1000}, std::size_t{100000}}) {
        if (n > max) continue;
        if (run(n) != 0) {
            std::fprintf(stderr, "TRANSCRIPT BENCH FAILED at %zu entries\n", n);
            return 1;
        }
    }
    std::printf("TRANSCRIPT BENCH OK\n");
    return 0;
}

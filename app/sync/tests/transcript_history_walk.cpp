// Seeded walk over the real store, ServerSync and WindowSync while a window takes a transcript's newest entries and asks
// for the older ones, written as a TLA+ trace module for app/sync/models/AppTranscriptHistoryTrace.tla (piece D1).
//
//   app_transcript_history_walk SEED STEPS OUT.tla [--faulty-below]
//
// --faulty-below records the window as if it had kept an entry before its first: the trace check must refuse it.
#include "transcript_log.h"

#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <memory>
#include <random>
#include <string>
#include <vector>

namespace sync_ns = nexus::app::sync;
namespace store_ns = nexus::app::store;

namespace {

constexpr std::uint64_t kSid = 5;
constexpr std::size_t kCap = 40;

// The number each entry's text begins with, by position; 0 where there is none.
template <class Source>
std::vector<unsigned long> versions(const Source& src, bool* ok) {
    std::vector<unsigned long> out(kCap, 0);
    for (const auto& rec : src.list(sync_ns::kKindSessionTranscriptEntry, sync_ns::transcript_entry_prefix(kSid))) {
        std::uint64_t sid = 0;
        sync_ns::SyncedTranscriptEntry e;
        if (!sync_ns::decode_transcript_entry(rec.value, sid, e) || sid != kSid || e.entry_seq > kCap) {
            *ok = false;
            continue;
        }
        out[e.entry_seq - 1] = std::strtoul(e.text.c_str(), nullptr, 10);
    }
    return out;
}

std::string tla(const std::vector<unsigned long>& v) {
    std::string s = "<<";
    for (std::size_t i = 0; i < v.size(); ++i) s += (i ? ", " : "") + std::to_string(v[i]);
    return s + ">>";
}

int run(std::uint32_t seed, int steps, const std::string& out_path, bool faulty_below) {
    std::mt19937 rng(seed);
    auto below = [&](unsigned n) { return static_cast<unsigned>(rng() % n); };
    store_ns::MemFs fs;
    std::unique_ptr<store_ns::Store> store;
    store_ns::OpenOptions opts;
    opts.auto_compact_bytes = 0;
    if (!store_ns::Store::open(fs, "history-walk", opts, store).is_ok()) return 1;
    sync_ns::TranscriptLog log;
    sync_ns::MemoryChannelPair pair;
    sync_ns::ServerSync srv(*store, pair.server_side());
    if (!srv.start().is_ok()) return 1;
    sync_ns::WindowOptions wo;
    wo.history_on_request = true;
    sync_ns::WindowSync win(pair.window_side(), wo);
    win.want_history(kSid);

    sync_ns::SessionProjectionInput in;
    in.session_id = kSid;
    in.driver_alive = true;
    unsigned long version = 0;
    bool up = true;
    // Some entries are long, so that a page or a tail ends on its bytes as well as on its count.
    const auto fresh = [&] {
        sync_ns::SyncedTranscriptEntry e;
        e.turn_id = 1;
        e.text = std::to_string(++version) + std::string(below(4) == 0 ? 9000 : 20, ' ');
        return e;
    };
    const auto publish = [&] { return sync_ns::publish_session_projection(*store, in, nullptr, &log).is_ok(); };
    for (std::size_t i = 0; i < 30; ++i) in.transcript_entries.push_back(fresh());
    if (!publish()) return 1;

    std::vector<std::string> records;
    auto record = [&](const char* op) -> bool {
        bool ok = true;
        const auto stored = versions(*store, &ok);
        auto held = versions(win, &ok);
        if (!ok) return false;
        if (faulty_below && win.history_first(kSid) > 1) held[0] = 1;
        records.push_back(std::string("[op |-> \"") + op + "\", seq |-> " + std::to_string(store->seq()) +
                          ", store |-> " + tla(stored) + ", at |-> " + std::to_string(win.applied_seq()) +
                          ", first |-> " + std::to_string(win.history_first(kSid)) + ", win |-> " + tla(held) + "]");
        return true;
    };
    // The first snapshot, its asks still unanswered.
    if (!win.tick().is_ok() || !srv.tick().is_ok() || !win.tick().is_ok() || !win.ready()) return 1;
    if (win.history_first(kSid) <= 1 || !record("start")) return 1;

    auto& entries = in.transcript_entries;
    for (int s = 0; s < steps; ++s) {
        const unsigned op = faulty_below ? 10u : below(16);
        const char* name = "take";
        if (op < 4 && entries.size() < kCap) {
            entries.push_back(fresh());
            if (!publish()) return 1;
            name = "append";
        } else if (op < 6 && !entries.empty()) {
            entries[below(static_cast<unsigned>(entries.size()))] = fresh();
            if (!publish()) return 1;
            name = "edit";
        } else if (op < 7 && !entries.empty()) {
            entries.resize(below(static_cast<unsigned>(entries.size())));
            if (!entries.empty()) entries[0] = fresh();
            if (!publish()) return 1;
            name = "shorter";
        } else if (op < 10) {
            if (!srv.tick().is_ok()) return 1;
            name = "serve";
        } else if (op < 13) {
            const auto st = win.tick();
            if (!st.is_ok()) return 1;
        } else if (op < 14) {
            if (up) {
                up = false;
                pair.set_outage(true);
                name = "drop";
            } else {
                for (const char* ch : {sync_ns::kChannelState, sync_ns::kChannelCmd, sync_ns::kChannelBlob})
                    pair.drop_channel_queues(ch);
                pair.set_outage(false);
                win.on_link_reconnected();
                up = true;
                name = "back";
            }
        } else if (op < 15) {
            if (!store->compact().is_ok()) return 1;
            name = "compact";
        } else if (up) {
            for (int i = 0; i < 64; ++i) {
                if (!win.tick().is_ok() || !srv.tick().is_ok()) return 1;
            }
            if (!win.tick().is_ok()) return 1;
            name = "settle";
        }
        if (!record(name)) return 1;
    }

    std::FILE* f = std::fopen(out_path.c_str(), "wb");
    if (!f) return 1;
    std::fprintf(f, "---- MODULE AppTranscriptHistoryTraceData ----\nEXTENDS Sequences, Integers\nTrace == <<\n");
    for (std::size_t i = 0; i < records.size(); ++i) {
        std::fprintf(f, "  %s%s\n", records[i].c_str(), i + 1 < records.size() ? "," : "");
    }
    std::fprintf(f, ">>\n====\n");
    if (std::fclose(f) != 0) return 1;
    std::printf("records %zu\n", records.size() - 1);
    return 0;
}

}  // namespace

int main(int argc, char** argv) {
    if (argc < 4) {
        std::fprintf(stderr, "usage: app_transcript_history_walk SEED STEPS OUT.tla [--faulty-below]\n");
        return 2;
    }
    bool faulty_below = false;
    for (int i = 4; i < argc; ++i) {
        if (std::strcmp(argv[i], "--faulty-below") == 0) faulty_below = true;
        else return 2;
    }
    return run(static_cast<std::uint32_t>(std::strtoul(argv[1], nullptr, 10)), std::atoi(argv[2]), argv[3],
               faulty_below);
}

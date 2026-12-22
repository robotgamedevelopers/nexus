// Seeded walk over the real transcript log, store and sync objects, written as a TLA+ trace module
// for app/sync/models/AppTranscriptTrace.tla (roadmap row 3.7).
//
//   app_transcript_walk SEED STEPS OUT.tla [--faulty-stale]
//
// --faulty-stale records the HideBus window as if a hidden put had been dropped instead of sent as
// an erase (the window keeps what the position held): the trace check must refuse it.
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
constexpr std::size_t kCap = 4;

struct Link {
    sync_ns::MemoryChannelPair pair;
    std::unique_ptr<sync_ns::ServerSync> srv;
    std::unique_ptr<sync_ns::WindowSync> win;
    bool up = true;
};

std::string value_of(const sync_ns::SyncedTranscriptEntry& e) { return e.peer ? "h" : "a"; }

sync_ns::SyncedTranscriptEntry entry_for(const std::string& v, std::uint64_t turn) {
    sync_ns::SyncedTranscriptEntry e;
    e.turn_id = turn;
    e.kind = sync_ns::SyncedTranscriptKind::Person;
    e.sealed = true;
    e.peer = v == "h";
    e.text = v == "h" ? "another AI asks" : "the person says";
    return e;
}

// Positions 1..kCap of a source's entry records, "-" where there is none.
template <class Source>
std::vector<std::string> positions(const Source& src, bool* ok) {
    std::vector<std::string> out(kCap, "-");
    for (const auto& rec : src.list(sync_ns::kKindSessionTranscriptEntry, sync_ns::transcript_entry_prefix(kSid))) {
        std::uint64_t sid = 0;
        sync_ns::SyncedTranscriptEntry e;
        if (!sync_ns::decode_transcript_entry(rec.value, sid, e) || sid != kSid || e.entry_seq == 0 ||
            e.entry_seq > kCap) {
            *ok = false;
            continue;
        }
        out[e.entry_seq - 1] = value_of(e);
    }
    return out;
}

std::string tla_seq(const std::vector<std::string>& v) {
    std::string s = "<<";
    for (std::size_t i = 0; i < v.size(); ++i) s += (i ? ", \"" : "\"") + v[i] + "\"";
    return s + ">>";
}

bool pump(store_ns::Store& store, Link& l) {
    for (int i = 0; i < 64; ++i) {
        if (!l.win->tick().is_ok() || !l.srv->tick().is_ok() || !l.win->tick().is_ok()) return false;
        if (l.win->applied_seq() == store.seq()) return true;
    }
    return l.win->applied_seq() == store.seq();
}

int run(std::uint32_t seed, int steps, const std::string& out_path, bool faulty_stale) {
    std::mt19937 rng(seed);
    auto below = [&](unsigned n) { return static_cast<unsigned>(rng() % n); };
    store_ns::MemFs fs;
    std::unique_ptr<store_ns::Store> store;
    store_ns::OpenOptions opts;
    opts.auto_compact_bytes = 0;
    if (!store_ns::Store::open(fs, "transcript-walk", opts, store).is_ok()) return 1;
    sync_ns::TranscriptLog log;

    const char* names[] = {"full", "hide"};
    Link links[2];
    for (int w = 0; w < 2; ++w) {
        links[w].srv = std::make_unique<sync_ns::ServerSync>(*store, links[w].pair.server_side());
        if (!links[w].srv->start().is_ok()) return 1;
        sync_ns::WindowOptions wo;
        wo.view = w == 0 ? sync_ns::TranscriptView::Full : sync_ns::TranscriptView::HideBus;
        links[w].win = std::make_unique<sync_ns::WindowSync>(links[w].pair.window_side(), wo);
    }

    sync_ns::SessionProjectionInput in;
    in.session_id = kSid;
    in.driver_alive = true;
    std::vector<std::string> src;
    std::uint64_t turn = 1;
    bool faked = false;
    std::vector<std::string> records;

    auto record = [&](const char* op, const std::vector<std::size_t>& writes) -> bool {
        bool ok = true;
        const auto stored = positions(*store, &ok);
        std::vector<std::string> wins[2];
        for (int w = 0; w < 2; ++w) wins[w] = positions(*links[w].win, &ok);
        if (!ok) return false;
        if (faulty_stale && !faked && std::strcmp(op, "sync") == 0 && links[1].up) {
            // A hidden position keeps what it showed before; or, failing that, any position shows "a".
            wins[1][0] = wins[1][0] == "a" ? "h" : "a";
            faked = true;
        }
        std::string w = "{";
        for (std::size_t i = 0; i < writes.size(); ++i) w += (i ? ", " : "") + std::to_string(writes[i]);
        w += "}";
        char buf[64];
        std::snprintf(buf, sizeof buf, "[full |-> %s, hide |-> %s]", links[0].up ? "TRUE" : "FALSE",
                      links[1].up ? "TRUE" : "FALSE");
        records.push_back(std::string("[op |-> \"") + op + "\", src |-> " + tla_seq(src) + ", store |-> " +
                          tla_seq(stored) + ", writes |-> " + w + ", up |-> " + buf + ", win |-> [full |-> " +
                          tla_seq(wins[0]) + ", hide |-> " + tla_seq(wins[1]) + "]]");
        return true;
    };
    auto publish = [&](bool fail, std::vector<std::size_t>& writes) -> bool {
        in.transcript_entries.clear();
        for (const auto& v : src) in.transcript_entries.push_back(entry_for(v, turn));
        const auto before = store->seq();
        if (fail) store->set_max_payload_for_test(1);
        const auto st = sync_ns::publish_session_projection(*store, in, nullptr, &log);
        if (fail) store->set_max_payload_for_test(0x7FFFFFFFu);
        if (!fail && !st.is_ok()) return false;
        if (fail && store->seq() != before) return false;  // a failed commit writes nothing
        if (store->seq() == before) return true;
        std::vector<store_ns::WatchEvent> evs;
        if (!store->poll_watches(before, evs).is_ok()) return false;
        for (const auto& ev : evs) {
            if (ev.kind != sync_ns::kKindSessionTranscriptEntry) continue;
            const auto at = ev.key.rfind('/');
            writes.push_back(static_cast<std::size_t>(std::strtoull(ev.key.c_str() + at + 1, nullptr, 16)));
        }
        return true;
    };
    auto sync_up = [&]() -> bool {
        for (auto& l : links) {
            if (l.up && !pump(*store, l)) return false;
        }
        return true;
    };

    if (!sync_up() || !record("start", {})) return 1;
    for (int s = 0; s < steps; ++s) {
        // The faulty run's one step is a sync, where its fabricated window is recorded.
        const unsigned op = (faulty_stale && s == 0) ? 11u : below(12);
        std::vector<std::size_t> writes;
        const char* name = nullptr;
        if (op < 3 && src.size() < kCap) {
            src.push_back(below(2) ? "a" : "h");
            name = "append";
        } else if (op < 4 && !src.empty()) {
            auto& v = src[below(static_cast<unsigned>(src.size()))];
            v = v == "a" ? "h" : "a";
            name = "edit";
        } else if (op < 5 && !src.empty()) {
            src.resize(below(static_cast<unsigned>(src.size())));
            name = "shrink";
        } else if (op < 8) {
            if (!publish(false, writes)) return 1;
            name = "publish";
        } else if (op < 9) {
            if (!publish(true, writes)) return 1;
            writes.clear();
            name = "failpublish";
        } else if (op < 10) {
            auto& l = links[below(2)];
            if (l.up) {
                l.up = false;
                l.pair.set_outage(true);
                name = "drop";
            } else {
                l.pair.drop_channel_queues(sync_ns::kChannelState);
                l.pair.set_outage(false);
                l.win->on_link_reconnected();
                l.up = true;
                if (!sync_up()) return 1;
                name = "reconnect";
            }
        } else if (op < 11) {
            if (!store->compact().is_ok()) return 1;
            name = "compact";
        } else {
            if (!sync_up()) return 1;
            name = "sync";
        }
        if (name == nullptr) {
            if (!sync_up()) return 1;
            name = "sync";
        }
        if (!record(name, writes)) return 1;
    }

    std::FILE* f = std::fopen(out_path.c_str(), "wb");
    if (!f) return 1;
    std::fprintf(f, "---- MODULE AppTranscriptTraceData ----\nEXTENDS Sequences, Integers\nTrace == <<\n");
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
        std::fprintf(stderr, "usage: app_transcript_walk SEED STEPS OUT.tla [--faulty-stale]\n");
        return 2;
    }
    bool faulty_stale = false;
    for (int i = 4; i < argc; ++i) {
        if (std::strcmp(argv[i], "--faulty-stale") == 0) faulty_stale = true;
        else return 2;
    }
    return run(static_cast<std::uint32_t>(std::strtoul(argv[1], nullptr, 10)), std::atoi(argv[2]), argv[3],
               faulty_stale);
}

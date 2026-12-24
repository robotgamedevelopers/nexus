// Seeded walk over the real transcript log, store and sync objects while a reply grows, written as a TLA+ trace
// module for app/sync/models/AppTranscriptGrowthTrace.tla (port piece D1).
//
//   app_transcript_growth_walk SEED STEPS OUT.tla [--faulty-extra]
//
// --faulty-extra records the store as if a piece of an older reply had been left behind: the trace check must
// refuse it.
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

std::string tla_text(const std::string& s) {
    std::string out = "<<";
    for (std::size_t i = 0; i < s.size(); ++i) out += (i ? ", \"" : "\"") + std::string(1, s[i]) + "\"";
    return out + ">>";
}

// The growing text the reader assembles, empty when there is none (or nothing published yet).
template <class Source>
std::string growing_of(const Source& src, bool* ok) {
    if (!src.get(sync_ns::kKindSessionTranscript, std::to_string(kSid)).has_value()) return {};
    std::uint64_t open = 0;
    std::vector<sync_ns::SyncedTranscriptEntry> entries;
    if (!sync_ns::read_session_transcript(src, kSid, open, entries)) {
        *ok = false;
        return {};
    }
    return !entries.empty() && !entries.back().sealed ? entries.back().text : std::string();
}

bool pump(store_ns::Store& store, Link& l) {
    for (int i = 0; i < 64; ++i) {
        if (!l.win->tick().is_ok() || !l.srv->tick().is_ok() || !l.win->tick().is_ok()) return false;
        if (l.win->applied_seq() == store.seq()) return true;
    }
    return true;    // a window shown nothing of the last transactions stays at its position
}

int run(std::uint32_t seed, int steps, const std::string& out_path, bool faulty_extra) {
    std::mt19937 rng(seed);
    auto below = [&](unsigned n) { return static_cast<unsigned>(rng() % n); };
    store_ns::MemFs fs;
    std::unique_ptr<store_ns::Store> store;
    store_ns::OpenOptions opts;
    opts.auto_compact_bytes = 0;
    if (!store_ns::Store::open(fs, "growth-walk", opts, store).is_ok()) return 1;
    auto log = std::make_unique<sync_ns::TranscriptLog>();

    Link links[2];
    for (int w = 0; w < 2; ++w) {
        links[w].srv = std::make_unique<sync_ns::ServerSync>(*store, links[w].pair.server_side());
        if (!links[w].srv->start().is_ok()) return 1;
        sync_ns::WindowOptions wo;
        wo.view = w == 0 ? sync_ns::TranscriptView::Full : sync_ns::TranscriptView::FoldPeers;
        links[w].win = std::make_unique<sync_ns::WindowSync>(links[w].pair.window_side(), wo);
    }

    sync_ns::SessionProjectionInput in;
    in.session_id = kSid;
    in.driver_alive = true;
    in.open_turn_id = 1;
    std::vector<std::string> records;

    auto record = [&](const char* op, std::uint64_t put) -> bool {
        bool ok = true;
        std::string pieces = "<<";
        std::size_t n = 0;
        for (const auto& rec : store->list(sync_ns::kKindSessionTranscriptGrowth)) {
            std::uint64_t sid = 0;
            bool peer = false;
            std::string text;
            if (!sync_ns::decode_transcript_growth(rec.value, sid, peer, text)) return false;
            pieces += (n++ ? ", " : "") + tla_text(text);
        }
        if (faulty_extra && std::strcmp(op, "sync") == 0) pieces += (n++ ? ", " : "") + tla_text("a");
        pieces += ">>";
        const std::string stored = growing_of(*store, &ok);
        const std::string full = growing_of(*links[0].win, &ok), fold = growing_of(*links[1].win, &ok);
        if (!ok) return false;
        records.push_back(std::string("[op |-> \"") + op + "\", text |-> " + tla_text(in.growing_text) + ", peer |-> " +
                          (in.growing_peer ? "TRUE" : "FALSE") + ", pieces |-> " + pieces + ", store |-> " +
                          tla_text(stored) + ", put |-> " + std::to_string(put) + ", up |-> [full |-> " +
                          (links[0].up ? "TRUE" : "FALSE") + ", fold |-> " + (links[1].up ? "TRUE" : "FALSE") +
                          "], win |-> [full |-> " + tla_text(full) + ", fold |-> " + tla_text(fold) + "]]");
        return true;
    };
    auto publish = [&](bool fail, std::uint64_t& put) -> bool {
        const auto before = store->seq();
        if (fail) store->set_max_payload_for_test(1);
        const auto st = sync_ns::publish_session_projection(*store, in, nullptr, log.get());
        if (fail) store->set_max_payload_for_test(0x7FFFFFFFu);
        if (!fail && !st.is_ok()) return false;
        if (store->seq() == before) return true;
        if (fail) return false;     // a failed commit writes nothing
        std::vector<store_ns::WatchEvent> evs;
        if (!store->poll_watches(before, evs).is_ok()) return false;
        for (const auto& ev : evs) {
            if (ev.kind != sync_ns::kKindSessionTranscriptGrowth || ev.op != store_ns::HistoryOp::Put) continue;
            std::uint64_t sid = 0;
            bool peer = false;
            std::string text;
            if (!sync_ns::decode_transcript_growth(ev.value, sid, peer, text)) return false;
            put += text.size();
        }
        return true;
    };
    auto sync_up = [&]() -> bool {
        for (auto& l : links) {
            if (l.up && !pump(*store, l)) return false;
        }
        return true;
    };

    if (!sync_up() || !record("start", 0)) return 1;
    for (int s = 0; s < steps; ++s) {
        const unsigned op = faulty_extra ? 15u : below(16);
        std::uint64_t put = 0;
        const char* name = "sync";
        if (op < 5 && in.growing_text.size() < kCap) {
            in.growing_text.push_back(below(2) ? 'a' : 'b');
            name = "grow";
        } else if (op < 7) {
            in.growing_text.assign(below(kCap + 1), 'a');
            for (char& c : in.growing_text) c = below(2) ? 'a' : 'b';
            in.growing_peer = below(2) != 0;
            name = "replace";
        } else if (op < 11) {
            if (!publish(false, put)) return 1;
            name = "publish";
        } else if (op < 12) {
            if (!publish(true, put)) return 1;
            name = "failpublish";
        } else if (op < 13) {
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
        } else if (op < 14) {
            if (!store->compact().is_ok()) return 1;
            name = "compact";
        } else if (op < 15) {
            log = std::make_unique<sync_ns::TranscriptLog>();
            name = "forget";
        } else if (!sync_up()) {
            return 1;
        }
        if (std::strcmp(name, "sync") == 0 && !sync_up()) return 1;
        if (!record(name, put)) return 1;
    }

    std::FILE* f = std::fopen(out_path.c_str(), "wb");
    if (!f) return 1;
    std::fprintf(f, "---- MODULE AppTranscriptGrowthTraceData ----\nEXTENDS Sequences, Integers\nTrace == <<\n");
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
        std::fprintf(stderr, "usage: app_transcript_growth_walk SEED STEPS OUT.tla [--faulty-extra]\n");
        return 2;
    }
    bool faulty_extra = false;
    for (int i = 4; i < argc; ++i) {
        if (std::strcmp(argv[i], "--faulty-extra") == 0) faulty_extra = true;
        else return 2;
    }
    return run(static_cast<std::uint32_t>(std::strtoul(argv[1], nullptr, 10)), std::atoi(argv[2]), argv[3],
               faulty_extra);
}

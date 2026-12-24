// A seeded walk of the real AttentionFacts (app/engine/attention_facts.h) for
// app/engine/models/EngineAttentionFactsTrace.tla: two sessions the poll sees busy, idle and down, two windows that
// view them, a link that ends, a store that cannot be written for a while; after each step the desk's marks and views
// and the store's records are recorded.
//
//   app_engine_attention_facts_walk <seed> <steps> <out.tla> [--faulty-forget]
//
// --faulty-forget records the store as a failed flush that forgot what it owed would leave it: never written again.
#include "app/engine/attention_facts.h"

#include "app/store/fs.h"
#include "app/sync/attention_record.h"

#include <cstdio>
#include <cstring>
#include <fstream>
#include <memory>
#include <random>
#include <sstream>
#include <string>
#include <vector>

namespace {

using namespace nexus::app;
using drivers::SessionActivity;
using Item = drivers::SessionSnapshot::TranscriptItem;

constexpr std::uint64_t kSessions = 2;
constexpr int kWindows = 2;

std::string client(int w) { return "w" + std::to_string(w); }

}  // namespace

int main(int argc, char** argv) {
    if (argc < 4) {
        std::fprintf(stderr, "usage: app_engine_attention_facts_walk <seed> <steps> <out.tla> [--faulty-forget]\n");
        return 2;
    }
    std::mt19937 rng(static_cast<unsigned>(std::stoul(argv[1])));
    const std::size_t steps = std::stoul(argv[2]);
    const bool faulty = argc > 4 && std::strcmp(argv[4], "--faulty-forget") == 0;

    store::MemFs fs;
    store::OpenOptions opts;
    opts.create_if_missing = true;
    std::unique_ptr<store::Store> st;
    if (!store::Store::open(fs, "state", opts, st).is_ok()) return 2;
    engine::AttentionFacts facts(*st, nullptr, [](std::uint64_t sid) { return sid <= kSessions; });
    if (!facts.open(1).is_ok()) return 2;

    struct Session {
        drivers::SessionSnapshot snap;
        SessionActivity activity = SessionActivity::Idle;
    };
    std::vector<Session> all(kSessions + 1);  // 1-based, as the model's
    std::uint64_t now = 1000;
    const auto poll = [&](std::uint64_t s, SessionActivity a) {
        Session& x = all[static_cast<std::size_t>(s)];
        x.activity = a;
        facts.session_polled(x.snap, s, a, ++now);
    };
    const auto say = [&](std::uint64_t s, bool asks) {
        Item prompt;
        prompt.kind = Item::Kind::UserPrompt;
        Item reply;
        reply.kind = Item::Kind::AiText;
        reply.text = asks ? "Shall I?" : "Done.";
        all[static_cast<std::size_t>(s)].snap.transcript = {prompt, reply};
    };
    for (std::uint64_t s = 1; s <= kSessions; ++s) poll(s, SessionActivity::Idle);

    bool bad = false;
    bool forgot = false;
    std::vector<std::string> records;
    std::string last_stored;
    const auto record = [&](const std::string& op) {
        std::ostringstream o;
        std::ostringstream stored;
        o << "[" << op << ", mark |-> <<";
        for (std::uint64_t s = 1; s <= kSessions; ++s) o << (s > 1 ? ", " : "") << facts.desk().mark(s).seq;
        o << ">>, viewer |-> <<";
        for (int w = 1; w <= kWindows; ++w) o << (w > 1 ? ", " : "") << facts.desk().viewing(client(w));
        stored << ">>, markStored |-> <<";
        for (std::uint64_t s = 1; s <= kSessions; ++s) {
            sync::AttentionRecord rec;
            const auto held = st->get(sync::kKindAttention, std::to_string(s));
            if (held && !sync::decode_attention_record(held->value, rec)) bad = true;
            stored << (s > 1 ? ", " : "") << rec.mark.seq;
        }
        stored << ">>, viewStored |-> <<";
        for (int w = 1; w <= kWindows; ++w) {
            std::uint64_t sid = 0;
            const auto held = st->get(sync::kKindWindowView, client(w));
            if (held && !sync::decode_attention_number(held->value, sid)) bad = true;
            stored << (w > 1 ? ", " : "") << sid;
        }
        if (!(faulty && forgot)) last_stored = stored.str();
        o << last_stored << ">>]";
        records.push_back(o.str());
    };
    record("op |-> \"init\"");
    while (records.size() <= steps && !bad) {
        const std::uint64_t s = 1 + rng() % kSessions;
        Session& x = all[static_cast<std::size_t>(s)];
        const bool asks = rng() % 2 == 0;
        const std::string of = ", s |-> " + std::to_string(s) + ", asks |-> " + (asks ? "TRUE" : "FALSE");
        switch (rng() % 9) {
            case 0:
                if (x.activity == SessionActivity::Busy) break;
                ++x.snap.next_turn;
                poll(s, SessionActivity::Busy);
                record("op |-> \"busy\"" + of);
                break;
            case 1:
            case 2:
                // Seen running, or opened and ended between two polls.
                if (x.activity != SessionActivity::Busy) ++x.snap.next_turn;
                say(s, asks);
                poll(s, SessionActivity::Idle);
                record("op |-> \"end\"" + of);
                break;
            case 3:
                if (x.activity == SessionActivity::Down) break;
                say(s, asks);
                poll(s, SessionActivity::Down);
                record("op |-> \"down\"" + of);
                break;
            case 4:
            case 5: {
                const int w = 1 + static_cast<int>(rng() % static_cast<unsigned>(kWindows));
                const std::uint64_t v = rng() % (kSessions + 1);
                if (!facts.view(client(w), v).is_ok()) bad = true;
                record("op |-> \"view\", w |-> " + std::to_string(w) + ", s |-> " + std::to_string(v));
                break;
            }
            case 6:
                if (rng() % 3 != 0) break;
                facts.link_ended();
                record("op |-> \"linkend\"");
                break;
            case 7:
                facts.fail_writes_for_test = !facts.fail_writes_for_test;
                record(std::string("op |-> \"broken\", asks |-> ") + (facts.fail_writes_for_test ? "TRUE" : "FALSE"));
                break;
            default:
                if (!facts.flush().is_ok()) forgot = true;
                record("op |-> \"flush\"");
                break;
        }
    }
    if (bad) {
        std::fprintf(stderr, "app_engine_attention_facts_walk: a record could not be read, or a view was refused\n");
        return 1;
    }
    std::ofstream out(argv[3]);
    out << "---- MODULE EngineAttentionFactsTraceData ----\nTrace == <<\n";
    for (std::size_t i = 0; i < records.size(); ++i) out << (i ? ",\n" : "") << records[i];
    out << "\n>>\n====\n";
    std::printf("records %zu\n", records.size());
    return out ? 0 : 2;
}

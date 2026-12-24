// A seeded walk of the real AiFacts (app/engine/ai_facts.h) for app/engine/models/EngineAiFactsTrace.tla: three AIs on
// one account whose sessions answer, are refused, have their hold lifted, lose the provider and open turns; after each
// step what the ai_info records in the store say is recorded.
//
//   app_engine_ai_facts_walk <seed> <steps> <out.tla> [--faulty-proof]
//
// --faulty-proof records an AI whose hold was lifted with no answer as ready, as the first draft showed it.
// The sessions' stored state (a hold, an error, text of a failed turn) outlives a reopened server, as the store's does.
#include "app/engine/ai_facts.h"

#include "app/store/fs.h"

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

struct EverythingThere final : engine::AiFileLook {
    int listable(const std::string&) override { return 0; }
    int executable(const std::string&) override { return 0; }
    engine::AiPlace place(const std::string&) override { return engine::AiPlace::Ordinary; }
    engine::AiGrant privacy(const std::string&, engine::AiPlace) override { return engine::AiGrant::Granted; }
    bool mac() const override { return false; }
};

constexpr std::size_t kSessions = 3;

#if defined(_WIN32)
const std::string kRoot = "C:/work/";
#else
const std::string kRoot = "/work/";
#endif

}  // namespace

int main(int argc, char** argv) {
    if (argc < 4) {
        std::fprintf(stderr, "usage: app_engine_ai_facts_walk <seed> <steps> <out.tla> [--faulty-proof]\n");
        return 2;
    }
    std::mt19937 rng(static_cast<unsigned>(std::stoul(argv[1])));
    const std::size_t steps = std::stoul(argv[2]);
    const bool faulty = argc > 4 && std::strcmp(argv[4], "--faulty-proof") == 0;

    store::MemFs fs;
    store::OpenOptions opts;
    opts.create_if_missing = true;
    std::unique_ptr<store::Store> st;
    if (!store::Store::open(fs, "state", opts, st).is_ok()) return 2;

    const std::vector<std::string> names = {"ada", "bo", "cy"};
    engine::AiFactsConfig config;
    migration::V1Account account;
    account.name = "shared";
    account.provider = "claude";
    config.registry.accounts.push_back(account);
    std::vector<drivers::SessionSnapshot> snaps(kSessions);
    for (std::size_t i = 0; i < kSessions; ++i) {
        migration::V1Ai ai;
        ai.name = names[i];
        ai.accounts = {"shared"};
        config.registry.ais.push_back(ai);
        snaps[i].config.ai_name = names[i];
        snaps[i].config.account = "shared";
        snaps[i].config.binary = kRoot + "bin/claude";
        snaps[i].config.project_dir = kRoot + names[i];
        snaps[i].driver_alive = true;
    }
    config.binaries["claude"] = kRoot + "bin/claude";
    config.look = std::make_shared<EverythingThere>();
    auto facts = std::make_unique<engine::AiFacts>(*st, config, nullptr);
    if (!facts->open().is_ok()) return 2;

    std::vector<std::string> records;
    std::uint64_t now = 1000;
    bool bad = false;
    const auto record = [&](const std::string& op, std::size_t s) {
        for (std::size_t i = 0; i < kSessions; ++i) facts->session_seen(snaps[i], i + 1, true);
        if (!facts->tick(++now).is_ok()) bad = true;
        std::ostringstream o;
        o << "[op |-> \"" << op << "\", s |-> " << s + 1 << ", shown |-> <<";
        bool needs = false;
        for (std::size_t i = 0; i < kSessions; ++i) {
            const auto rec = st->get(sync::kKindAiInfo, names[i]);
            sync::AiInfoRecord info;
            if (!rec || !sync::decode_ai_info_record(rec->value, info) || info.accounts.size() != 1) {
                bad = true;
            } else {
                needs = info.accounts.front().needs_sign_in;
            }
            std::string shown = sync::ai_readiness_name(info.readiness);
            if (faulty && op == "lift" && i == s) shown = "ready";
            o << (i ? ", " : "") << '"' << shown << '"';
        }
        o << ">>, needs |-> " << (needs ? "TRUE" : "FALSE") << "]";
        records.push_back(o.str());
    };
    record("init", 0);
    while (records.size() <= steps && !bad) {
        const std::size_t s = rng() % kSessions;
        drivers::SessionSnapshot& snap = snaps[s];
        const bool lost = snap.last_turn_errored && snap.last_error_code == "unreachable";
        // The turn a step opens; and text it may leave behind, which is no answer when the turn then failed.
        const auto open_turn = [&] {
            snap.turn_answered = false;
            snap.last_turn_errored = false;
            snap.last_error_code.clear();
            return snap.next_turn++;
        };
        const auto say = [&](std::uint64_t turn) {
            drivers::SessionSnapshot::TranscriptItem text;
            text.kind = drivers::SessionSnapshot::TranscriptItem::Kind::AiText;
            text.turn = turn;
            snap.transcript.push_back(text);
        };
        const bool half = rng() % 2 == 0;
        switch (rng() % 9) {
            case 0:
            case 1: {
                // A turn left open (across a reopened server too) or a new one. Seen while it is open, or ended between
                // two polls: known by its text alone, or, ended with none, by the driver's flag alone.
                const bool standing = snap.open_turn != 0 && !snap.turn_answered && !snap.last_turn_errored;
                const std::uint64_t turn = standing ? snap.open_turn : open_turn();
                const bool by_text = !half && rng() % 2 == 0;
                snap.sign_in_held = false;
                snap.open_turn = half ? turn : 0;
                snap.turn_answered = !by_text;
                if (by_text) say(turn);
                record("answer", s);
                break;
            }
            case 2: {
                if (snap.sign_in_held) break;
                const std::uint64_t turn = open_turn();
                if (half) say(turn);
                snap.open_turn = 0;
                snap.sign_in_held = true;
                snap.last_turn_errored = true;
                snap.last_error_code = "no_credential";
                record("refuse", s);
                break;
            }
            case 3:
                if (!snap.sign_in_held) break;
                snap.sign_in_held = false;
                record("lift", s);
                break;
            case 4: {
                if (snap.sign_in_held || lost) break;
                const std::uint64_t turn = open_turn();
                if (half) say(turn);
                snap.open_turn = 0;
                snap.last_turn_errored = true;
                snap.last_error_code = "unreachable";
                record("lose", s);
                break;
            }
            case 5:
                if (!lost) break;
                snap.open_turn = open_turn();
                record("open", s);
                break;
            case 6:
                facts->signed_in("shared");
                record("signin", s);
                break;
            case 7:
                snap.driver_alive = false;
                facts->session_seen(snap, s + 1, true);
                snap.driver_alive = true;
                record("start", s);
                break;
            default:
                if (rng() % 3 != 0) break;
                facts = std::make_unique<engine::AiFacts>(*st, config, nullptr);
                if (!facts->open().is_ok()) bad = true;
                record("reopen", s);
                break;
        }
    }
    if (bad) {
        std::fprintf(stderr, "app_engine_ai_facts_walk: a record could not be written or read\n");
        return 1;
    }
    std::ofstream out(argv[3]);
    out << "---- MODULE EngineAiFactsTraceData ----\nTrace == <<\n";
    for (std::size_t i = 0; i < records.size(); ++i) out << (i ? ",\n" : "") << records[i];
    out << "\n>>\n====\n";
    std::printf("records %zu\n", records.size());
    return out ? 0 : 2;
}

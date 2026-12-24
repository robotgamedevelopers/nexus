// Trace walk for AppBlobResolve (app/sync/models/AppBlobResolveTrace.tla): a seeded walk over the real ServerSync
// and WindowSync on a memory link, with a resolver of its own standing in for the engine's reply image reader. Each
// step asks for a blob (again, if it likes), ends a resolver job with the file as it is then, lets shown
// bytes go, or starts afresh, and now and then a file is written again; then both ends are pumped until
// the link is quiet and the code's own state is recorded: what the window holds for each id, what the server holds
// and awaits, the jobs open, and how often ServerSync called the resolver.
//
//   app_sync_blob_walk SEED STEPS OUT.tla [--faulty-resolvetwice | --faulty-keep]
//
// --faulty-resolvetwice records, once, a second resolver call and job for an id already awaited (what a server
// that forgot it awaits an answer would do): the trace check must refuse it. --faulty-keep answers with put_blob, which
// holds the bytes: refused too.
#include "sync.h"

#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <map>
#include <memory>
#include <random>
#include <string>
#include <vector>

namespace sync_ns = nexus::app::sync;
namespace store_ns = nexus::app::store;

namespace {

const char* const kIds[] = {"a", "b"};

struct World {
    std::unique_ptr<store_ns::MemFs> fs;
    std::unique_ptr<store_ns::Store> store;
    std::unique_ptr<sync_ns::MemoryChannelPair> link;
    std::unique_ptr<sync_ns::ServerSync> srv;
    std::unique_ptr<sync_ns::WindowSync> win;
    std::map<std::string, bool> asked;      // the window has asked for it (the model's "idle" is never asked)
    std::map<std::string, std::string> jobs;  // open resolver jobs: id -> outcome
    std::map<std::string, int> calls;       // resolver calls, by id
    std::map<std::string, int> file;        // how often each id's file was written again
    std::mt19937* rng = nullptr;
    int generation = 0;
};

bool start(World& w) {
    w.win.reset();
    w.srv.reset();
    w.link.reset();
    w.store.reset();
    w.fs = std::make_unique<store_ns::MemFs>();
    if (!store_ns::Store::open(*w.fs, "blob-walk-" + std::to_string(++w.generation), store_ns::OpenOptions{}, w.store)
             .is_ok()) {
        return false;
    }
    w.link = std::make_unique<sync_ns::MemoryChannelPair>();
    w.srv = std::make_unique<sync_ns::ServerSync>(*w.store, w.link->server_side());
    w.asked.clear();
    w.jobs.clear();
    w.calls.clear();
    w.file.clear();
    w.srv->set_blob_resolver([&w](const std::string& id) {
        ++w.calls[id];
        sync_ns::ServerSync::BlobResolution r;
        const auto pick = static_cast<unsigned>((*w.rng)() % 3u);
        if (pick == 0) {
            r.refusal = "not-image";
        } else {
            r.later = true;
            w.jobs[id] = pick == 1 ? "ok" : "no";
        }
        return r;
    });
    if (!w.srv->start().is_ok()) return false;
    w.win = std::make_unique<sync_ns::WindowSync>(w.link->window_side());
    return true;
}

bool pump(World& w) {
    for (int i = 0; i < 8; ++i) {
        if (!w.win->tick().is_ok() || !w.srv->tick().is_ok()) return false;
    }
    return w.win->tick().is_ok();
}

std::string win_state(const World& w, const std::string& id) {
    if (w.win->get_blob(id)) return "shown";
    if (w.win->blob_refusal(id)) return "refused";
    return w.asked.count(id) ? "asked" : "idle";
}

std::string record(const World& w, const std::string& op, const std::string& id, const std::string& outcome,
                   bool fabricate_twice) {
    std::string win = "[", held = "{", awaited = "{", jobs = "[", calls = "[", file = "[", have = "[";
    bool first_held = true, first_awaited = true;
    for (const char* id_c : kIds) {
        const std::string i = id_c;
        const bool sep = i != kIds[0];
        win += std::string(sep ? ", " : "") + i + " |-> \"" + win_state(w, i) + "\"";
        if (w.srv->holds_blob(i)) {
            held += std::string(first_held ? "" : ", ") + "\"" + i + "\"";
            first_held = false;
        }
        if (w.srv->blob_awaited(i)) {
            awaited += std::string(first_awaited ? "" : ", ") + "\"" + i + "\"";
            first_awaited = false;
        }
        const bool fake = fabricate_twice && i == id;
        const int open = static_cast<int>(w.jobs.count(i)) + (fake ? 1 : 0);
        const auto c = w.calls.find(i);
        const int called = (c == w.calls.end() ? 0 : c->second) + (fake ? 1 : 0);
        jobs += std::string(sep ? ", " : "") + i + " |-> " + std::to_string(open);
        calls += std::string(sep ? ", " : "") + i + " |-> " + std::to_string(called);
        const auto written = w.file.find(i);
        file += std::string(sep ? ", " : "") + i + " |-> " + std::to_string(written == w.file.end() ? 0 : written->second);
        const auto shown = w.win->get_blob(i);
        have += std::string(sep ? ", " : "") + i + " |-> " + std::to_string(shown && shown->size() == 1 ? (*shown)[0] : 0);
    }
    win += "]";
    held += "}";
    awaited += "}";
    jobs += "]";
    calls += "]";
    file += "]";
    have += "]";
    return "[op |-> \"" + op + "\", id |-> \"" + id + "\", outcome |-> \"" + outcome + "\", win |-> " + win +
           ", held |-> " + held + ", awaited |-> " + awaited + ", jobs |-> " + jobs + ", calls |-> " + calls + ", file |-> " + file +
           ", have |-> " + have + "]";
}

}  // namespace

int main(int argc, char** argv) {
    if (argc < 4) {
        std::fprintf(stderr, "usage: app_sync_blob_walk SEED STEPS OUT.tla [--faulty-resolvetwice | --faulty-keep]\n");
        return 2;
    }
    const std::uint32_t seed = static_cast<std::uint32_t>(std::strtoul(argv[1], nullptr, 10));
    const int steps = std::atoi(argv[2]);
    const std::string out_path = argv[3];
    bool faulty = false, keep = false;
    for (int i = 4; i < argc; ++i) {
        if (std::strcmp(argv[i], "--faulty-resolvetwice") == 0) faulty = true;
        else if (std::strcmp(argv[i], "--faulty-keep") == 0) keep = true;
        else return 2;
    }

    std::mt19937 rng(seed);
    World w;
    w.rng = &rng;
    std::vector<std::string> records;
    if (!start(w) || !pump(w)) return 1;
    records.push_back(record(w, "start", "a", "", false));
    bool fault_fired = false;

    // A faulty walk goes on until its fault has fired (an ask for an awaited id), within a bound.
    while (static_cast<int>(records.size()) < steps + 1 || ((faulty || keep) && !fault_fired && records.size() < 100000)) {
        if (rng() % 4u == 0) {
            int& written = w.file[kIds[rng() % 2u]];
            written = (written + 1) % 200;
        }
        // What may happen now: ask for an id not shown; end an open job; or, now and then, start afresh.
        std::vector<std::string> can_ask;
        for (const char* i : kIds) {
            if (win_state(w, i) != "shown") can_ask.push_back(i);
        }
        if (can_ask.size() < 2 && rng() % 3u == 0) {
            const std::string id = win_state(w, kIds[0]) == "shown" ? kIds[0] : kIds[1];
            if (!w.win->take_blob(id)) return 1;
            w.asked.erase(id);
            records.push_back(record(w, "letgo", id, "", false));
            continue;
        }
        std::vector<std::string> can_end;
        for (const auto& [i, o] : w.jobs) {
            (void)o;
            can_end.push_back(i);
        }
        const auto roll = static_cast<unsigned>(rng() % 10u);
        if ((can_ask.empty() && can_end.empty()) || roll == 0) {
            if (!start(w) || !pump(w)) return 1;
            records.push_back(record(w, "start", "a", "", false));
            continue;
        }
        if (!can_end.empty() && (can_ask.empty() || roll < 5)) {
            const std::string id = can_end[rng() % can_end.size()];
            const std::string outcome = w.jobs[id];
            w.jobs.erase(id);
            // The engine's answer on its loop: answer_blob or refuse_blob.
            const store_ns::Bytes read{static_cast<std::uint8_t>(w.file[id])};
            const sync_ns::Status s = outcome != "ok" ? w.srv->refuse_blob(id, "not-image")
                                      : keep          ? w.srv->put_blob(id, read)
                                                      : w.srv->answer_blob(id, read);
            fault_fired = fault_fired || (keep && outcome == "ok");
            if (!s.is_ok() || !pump(w)) return 1;
            records.push_back(record(w, "job", id, outcome, false));
            continue;
        }
        const std::string id = can_ask[rng() % can_ask.size()];
        const bool was_awaited = w.srv->blob_awaited(id);
        if (!w.win->request_blob(id).is_ok()) return 1;
        w.asked[id] = true;
        if (!pump(w)) return 1;
        const bool fabricate = faulty && !fault_fired && was_awaited;
        fault_fired = fault_fired || fabricate;
        records.push_back(record(w, "ask", id, "", fabricate));
    }
    if ((faulty || keep) && !fault_fired) {
        std::fprintf(stderr, "blob_resolve_walk: the fault never fired\n");
        return 1;
    }

    std::FILE* f = std::fopen(out_path.c_str(), "wb");
    if (f == nullptr) return 1;
    std::string mod = out_path;
    if (const auto slash = mod.find_last_of("/\\"); slash != std::string::npos) mod = mod.substr(slash + 1);
    if (mod.size() > 4 && mod.compare(mod.size() - 4, 4, ".tla") == 0) mod.resize(mod.size() - 4);
    std::fprintf(f, "---- MODULE %s ----\nEXTENDS Sequences, Integers\nTrace == <<\n", mod.c_str());
    for (std::size_t i = 0; i < records.size(); ++i) {
        std::fprintf(f, "  %s%s\n", records[i].c_str(), i + 1 < records.size() ? "," : "");
    }
    std::fprintf(f, ">>\n====\n");
    std::fclose(f);
    std::printf("blob_resolve_walk: seed %u records %zu%s\n", seed, records.size(), faulty || keep ? " (faulty)" : "");
    return 0;
}

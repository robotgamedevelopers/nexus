// Trace walk for AppUpload (app/sync/models/AppUploadTrace.tla): a seeded walk over the real ServerSync and
// WindowSync on a memory link, with a receiver of its own standing in for the engine's attachment placement. Each
// step sends an upload (of zero, one, one and a half or two chunks), ends a receiver job, drops the link, replaces the window
// with a new one whose ids start again (the old one's jobs still open), ends one of those, or starts afresh; then both ends are pumped until the link is quiet and the code's own state is recorded: each upload's
// answer as the window holds it, what the server owes and has arriving, the jobs open, how often ServerSync called
// the receiver, and whether it got the bytes whole.
//
//   app_sync_upload_walk SEED STEPS OUT.tla [--faulty-twice | --faulty-byid]
//
// --faulty-twice records, once, a second receiver call for an upload (what a server that took a chunk again after
// the whole had arrived would do): the trace check must refuse it.
// --faulty-byid answers, once, the new window's upload with the end of an old window's job of the same id, as a server
// that answered by id would do: the real ServerSync sends it, and the trace check must refuse it.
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
    std::map<std::string, std::uint64_t> upload;    // model id -> the window's upload id
    std::map<std::uint64_t, std::string> model_id;  // and back
    std::map<std::string, store_ns::Bytes> sent;    // what the window sent, by model id
    struct Job {
        std::string outcome;
        std::uint64_t ticket = 0;
    };
    std::map<std::string, Job> jobs;                       // this window's open receiver jobs, by model id
    std::vector<std::pair<std::string, Job>> old_jobs;     // those of the windows before it
    std::map<std::string, int> calls;               // receiver calls, by model id
    std::map<std::string, bool> whole;              // the receiver got exactly what was sent
    std::uint64_t conn = 1;
    std::mt19937* rng = nullptr;
    int generation = 0;
};

bool start(World& w) {
    w.win.reset();
    w.srv.reset();
    w.link.reset();
    w.store.reset();
    w.fs = std::make_unique<store_ns::MemFs>();
    if (!store_ns::Store::open(*w.fs, "upload-walk-" + std::to_string(++w.generation), store_ns::OpenOptions{},
                               w.store)
             .is_ok()) {
        return false;
    }
    w.link = std::make_unique<sync_ns::MemoryChannelPair>();
    w.srv = std::make_unique<sync_ns::ServerSync>(*w.store, w.link->server_side());
    w.upload.clear();
    w.model_id.clear();
    w.sent.clear();
    w.jobs.clear();
    w.old_jobs.clear();
    w.calls.clear();
    w.whole.clear();
    w.conn = 1;
    w.srv->set_active_connection(w.conn);
    w.srv->set_upload_receiver([&w](sync_ns::ServerSync::Upload up) {
        const auto m = w.model_id.find(up.id);
        const std::string id = m == w.model_id.end() ? std::string("?") : m->second;
        ++w.calls[id];
        w.whole[id] = w.sent.count(id) != 0 && w.sent[id] == up.bytes;
        sync_ns::ServerSync::UploadDecision d;
        const auto pick = static_cast<unsigned>((*w.rng)() % 3u);
        if (pick == 0) {
            d.refusal = "bad-name";
        } else {
            d.later = true;
            w.jobs[id] = {pick == 1 ? "ok" : "no", up.ticket};
        }
        return d;
    });
    if (!w.srv->start().is_ok()) return false;
    w.win = std::make_unique<sync_ns::WindowSync>(w.link->window_side());
    return true;
}

bool pump(World& w) {
    // Enough rounds for two chunks each way, one at a time, and the answers.
    for (int i = 0; i < 16; ++i) {
        if (!w.win->tick().is_ok() || !w.srv->tick().is_ok()) return false;
    }
    return w.win->tick().is_ok();
}

std::string win_state(const World& w, const std::string& id) {
    const auto u = w.upload.find(id);
    if (u == w.upload.end()) return "none";
    if (const auto a = w.win->upload_answer(u->second)) {
        if (a->placed) return "placed";
        return a->text == "link-lost" ? "lost" : "refused";
    }
    return "sending";
}

std::string record(const World& w, const std::string& op, const std::string& id, const std::string& outcome,
                   bool fabricate_twice) {
    std::string win = "[", awaited = "{", jobs = "[", calls = "[", whole = "[";
    bool first_awaited = true;
    for (const char* id_c : kIds) {
        const std::string i = id_c;
        const bool sep = i != kIds[0];
        win += std::string(sep ? ", " : "") + i + " |-> \"" + win_state(w, i) + "\"";
        const auto u = w.upload.find(i);
        if (u != w.upload.end() && w.srv->upload_awaited(u->second)) {
            awaited += std::string(first_awaited ? "" : ", ") + "\"" + i + "\"";
            first_awaited = false;
        }
        const auto c = w.calls.find(i);
        const int called = (c == w.calls.end() ? 0 : c->second) + (fabricate_twice && i == id ? 1 : 0);
        const auto h = w.whole.find(i);
        jobs += std::string(sep ? ", " : "") + i + " |-> " + std::to_string(w.jobs.count(i));
        calls += std::string(sep ? ", " : "") + i + " |-> " + std::to_string(called);
        whole += std::string(sep ? ", " : "") + i + " |-> " + (h != w.whole.end() && h->second ? "TRUE" : "FALSE");
    }
    win += "]";
    awaited += "}";
    jobs += "]";
    calls += "]";
    whole += "]";
    return "[op |-> \"" + op + "\", id |-> \"" + id + "\", outcome |-> \"" + outcome + "\", win |-> " + win +
           ", awaited |-> " + awaited + ", jobs |-> " + jobs + ", old |-> " + std::to_string(w.old_jobs.size()) + ", calls |-> " + calls + ", whole |-> " + whole +
           ", arriving |-> " + std::to_string(w.srv->uploads_arriving()) +
           ", unanswered |-> " + std::to_string(w.win->uploads_unanswered()) + "]";
}

}  // namespace

int main(int argc, char** argv) {
    if (argc < 4) {
        std::fprintf(stderr, "usage: app_sync_upload_walk SEED STEPS OUT.tla [--faulty-twice | --faulty-byid]\n");
        return 2;
    }
    const std::uint32_t seed = static_cast<std::uint32_t>(std::strtoul(argv[1], nullptr, 10));
    const int steps = std::atoi(argv[2]);
    const std::string out_path = argv[3];
    bool faulty = false;
    bool by_id = false;
    for (int i = 4; i < argc; ++i) {
        if (std::strcmp(argv[i], "--faulty-twice") == 0) faulty = true;
        else if (std::strcmp(argv[i], "--faulty-byid") == 0) faulty = by_id = true;
        else return 2;
    }

    std::mt19937 rng(seed);
    World w;
    w.rng = &rng;
    std::vector<std::string> records;
    if (!start(w) || !pump(w)) return 1;
    records.push_back(record(w, "start", "a", "", false));
    bool fault_fired = false;
    const std::size_t sizes[] = {0, 5, sync_ns::kUploadChunkBytes + 7, 2 * sync_ns::kUploadChunkBytes};

    // A faulty walk goes on until its fault has fired (an upload sent), within a bound.
    while (static_cast<int>(records.size()) < steps + 1 || (faulty && !fault_fired && records.size() < 100000)) {
        std::vector<std::string> can_send;
        for (const char* i : kIds) {
            if (w.upload.count(i) == 0) can_send.push_back(i);
        }
        std::vector<std::string> can_end;
        for (const auto& [i, o] : w.jobs) {
            (void)o;
            can_end.push_back(i);
        }
        const auto roll = static_cast<unsigned>(rng() % 12u);
        if ((can_send.empty() && can_end.empty()) || roll == 0) {
            if (!start(w) || !pump(w)) return 1;
            records.push_back(record(w, "start", "a", "", false));
            continue;
        }
        if (roll == 1) {
            // The link ends: a new connection on the server, both channels emptied, the window told.
            w.srv->unbind_connection(w.conn);
            w.srv->set_active_connection(++w.conn);
            for (const char* ch : {sync_ns::kChannelState, sync_ns::kChannelCmd, sync_ns::kChannelBlob}) {
                w.link->drop_channel_queues(ch);
            }
            w.win->on_link_reconnected();
            if (!pump(w)) return 1;
            records.push_back(record(w, "drop", "a", "", false));
            continue;
        }
        if (roll == 2) {
            // The window is replaced: a new one, on a new connection, counts its uploads from 1 again.
            w.srv->unbind_connection(w.conn);
            w.srv->set_active_connection(++w.conn);
            for (const char* ch : {sync_ns::kChannelState, sync_ns::kChannelCmd, sync_ns::kChannelBlob}) {
                w.link->drop_channel_queues(ch);
            }
            w.win = std::make_unique<sync_ns::WindowSync>(w.link->window_side());
            for (auto& [i, job] : w.jobs) w.old_jobs.emplace_back(i, job);
            w.jobs.clear();
            w.upload.clear();
            w.model_id.clear();
            w.sent.clear();
            w.calls.clear();
            w.whole.clear();
            if (!pump(w)) return 1;
            records.push_back(record(w, "restart", "a", "", false));
            continue;
        }
        if (!w.old_jobs.empty() && roll < 5) {
            const auto [id, job] = w.old_jobs.front();
            w.old_jobs.erase(w.old_jobs.begin());
            std::uint64_t ticket = job.ticket;
            const auto now = w.jobs.find(id);
            if (by_id && !fault_fired && now != w.jobs.end() && w.srv->upload_awaited(w.upload[id])) {
                ticket = now->second.ticket;
                fault_fired = true;
            }
            const sync_ns::Status s = job.outcome == "ok" ? w.srv->place_upload(ticket, "incoming/old/f")
                                                          : w.srv->refuse_upload(ticket, "unwritable");
            if (!s.is_ok() || !pump(w)) return 1;
            records.push_back(record(w, "old", id, job.outcome, false));
            continue;
        }
        if (!can_end.empty() && (can_send.empty() || roll < 6)) {
            const std::string id = can_end[rng() % can_end.size()];
            const std::string outcome = w.jobs[id].outcome;
            const std::uint64_t ticket = w.jobs[id].ticket;
            w.jobs.erase(id);
            const std::uint64_t up = w.upload[id];
            const bool owed = w.srv->upload_awaited(up);
            // The engine's answer on its loop: place_upload or refuse_upload.
            const sync_ns::Status s = outcome == "ok" ? w.srv->place_upload(ticket, "incoming/0123456789abcdef01234567/f")
                                                      : w.srv->refuse_upload(ticket, "unwritable");
            if (!s.is_ok() || !pump(w)) return 1;
            records.push_back(record(w, owed ? "job" : "stale", id, outcome, false));
            continue;
        }
        const std::string id = can_send[rng() % can_send.size()];
        store_ns::Bytes bytes(sizes[rng() % 4u]);
        for (std::size_t k = 0; k < bytes.size(); k += 4093) bytes[k] = static_cast<std::uint8_t>(rng());
        w.sent[id] = bytes;
        std::uint64_t up = 0;
        if (!w.win->send_upload("7", "f-" + id, std::move(bytes), &up).is_ok()) return 1;
        w.upload[id] = up;
        w.model_id[up] = id;
        if (!pump(w)) return 1;
        const bool fabricate = faulty && !by_id && !fault_fired;
        fault_fired = fault_fired || fabricate;
        records.push_back(record(w, "send", id, "", fabricate));
    }
    if (faulty && !fault_fired) {
        std::fprintf(stderr, "upload_walk: the fault never fired\n");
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
    std::printf("upload_walk: seed %u records %zu%s\n", seed, records.size(), faulty ? " (faulty)" : "");
    return 0;
}

// Trace walk binding app/drivers/models/VendorConversation.tla to the real DriverSessionManager: a seeded walk of one
// Claude session with a stand-in for the harness that keeps each conversation by the directory it was held in, as the
// vendors do. After every step it records the session's own fields and what the stand-in knows; TLC checks the record.
//
// By seed the session begins new, as an import leaves one that goes on (its directory recorded or not), or as one that
// starts afresh. --faulty-forgotten records an owed summary as not owed at one step: Matches must be violated.
#include "sessions.h"
#include "walk.h"

#include <cstdlib>
#include <map>
#include <memory>
#include <string>
#include <vector>

namespace {

using namespace nexus::app::drivers;
namespace st = nexus::app::store;

[[noreturn]] void die(const std::string& why) {
    std::fprintf(stderr, "vendor_conversation_walk: %s\n", why.c_str());
    std::abort();
}

void must(const Status& s, const char* what) {
    if (!s.is_ok()) die(std::string(what) + ": " + s.message());
}

std::string dir_of(const std::string& d) { return "/walk/" + d; }
std::string short_of(const std::string& path) { return path.empty() ? "-" : path.substr(path.rfind('/') + 1); }

struct Held {
    std::string dir;
    bool knows = false;
};

struct Walk {
    std::map<std::string, Held> harness;  // the stand-in's conversations, by id
    int next_id = 1;
    bool gave_summary = false, prompted = false, lost = false, reached = true;
    std::size_t prompted_spawn = 0;  // which driver the last prompt was written to
    std::string refused;  // the last id it said it does not have
    st::MemFs mem;
    std::unique_ptr<st::Store> store;
    MockProcessHost host{[this](std::string_view line) -> std::vector<std::string> {
        if (line.find("\"user\"") != std::string_view::npos) {
            prompted = true;
            prompted_spawn = host.spawned_specs().size();
            gave_summary = line.find("continues in a fresh harness session") != std::string_view::npos;
        }
        return {};
    }};
    std::unique_ptr<DriverSessionManager> mgr;
    std::uint64_t now = 1000;

    const SessionSnapshot& snap() const { return *mgr->session("7"); }

    void open() {
        must(DriverSessionManager::open(*store, host, "guid-w", "/srv", mgr, {}, now += 10), "open");
        mgr->set_wall_wrapper([](const SessionConfig&, const HarnessLaunchOptions&, std::vector<std::string>& argv,
                                 std::vector<int>&) {
            argv.insert(argv.begin(), {"/usr/bin/env", "--"});
            return Status::ok();
        });
    }
    // What the stand-in does once started: the conversation it was told to resume, when it has it here, or a new one.
    void report() {
        const HarnessLaunchSpec& spec = host.spawned_specs().back();
        std::string id;
        for (std::size_t i = 0; i + 1 < spec.argv.size(); ++i) {
            if (spec.argv[i] == "--resume") id = spec.argv[i + 1];
        }
        const auto at = harness.find(id);
        if (!id.empty() && (at == harness.end() || at->second.dir != short_of(spec.cwd))) {
            // As Claude does: it says so on its standard error, and exits.
            refused = id;
            host.enqueue_stderr_bytes_all("No conversation found with session ID: " + id + "\n");
            host.exit_all(1);
            const std::size_t before = host.spawned_specs().size();
            for (int i = 0; i < 20 && snap().driver_alive && host.spawned_specs().size() == before; ++i) {
                (void)mgr->poll_session("7", 0, now += 10);
            }
            if (snap().driver_alive && host.spawned_specs().size() == before) die("the driver did not end");
            return;
        }
        if (id.empty()) {
            id = "0c0c0c0c-0000-4000-8000-" + std::to_string(100000000000 + next_id++);
            harness[id] = Held{short_of(spec.cwd), snap().transcript.empty()};
        }
        host.enqueue_stdout_all(R"({"type":"system","subtype":"init","session_id":")" + id + "\"}");
        must(mgr->poll_session("7", 0, now += 10), "poll");
        if (snap().vendor_session_id != id) die("the session did not take the harness's id");
    }
};

}  // namespace

int main(int argc, char** argv) {
    walk::Args args;
    if (!walk::parse(argc, argv, args)) return 2;
    Walk w;
    must(st::Store::open(w.mem, "walk", st::OpenOptions{}, w.store), "store");
    {
        SessionSnapshot s;
        s.config.session_id = "7";
        s.config.ai_name = "ada";
        s.config.harness = Harness::Claude;
        s.config.binary = "/usr/bin/claude";
        s.config.account_home = "/walk/account";
        s.config.project_dir = dir_of("a");
        const unsigned as = args.seed % 4;  // 0 new, 1 and 2 goes on, 3 afresh
        if (as != 0) {
            using Item = SessionSnapshot::TranscriptItem;
            s.transcript.push_back(Item{Item::Kind::UserPrompt, 1, "Plant beans."});
            s.transcript.push_back(Item{Item::Kind::AiText, 1, "Planted."});
            s.next_turn = 2;
        }
        if (as == 1 || as == 2) {
            s.vendor_session_id = "0a0a0a0a-0000-4000-8000-000000000001";
            if (as == 1) s.vendor_session_dir = s.config.project_dir;
            w.harness[s.vendor_session_id] = Held{"a", true};
        }
        s.summary_owed = as == 3;
        must(w.store->transact([&](st::Transaction& tx) {
            return tx.put(std::string(DriverSessionManager::kSessionKind), "7", encode_session_record(s),
                          st::SchemaVersion{1, 1, 1});
        }), "seed the record");
    }
    w.open();

    std::vector<std::string> records;
    bool faulted = false;
    const auto record = [&](const char* op, const std::string& arg = "-") {
        const SessionSnapshot& s = w.snap();
        const bool hist = !s.transcript.empty();
        const auto held = w.harness.find(s.vendor_session_id);
        const bool has = held != w.harness.end(), has_id = !s.vendor_session_id.empty();
        bool owed = s.summary_owed;
        if (args.faulty == "forgotten" && owed && !faulted) {
            owed = false;
            faulted = true;
        }
        using walk::boolean;
        records.push_back(std::string("[op |-> \"") + op + "\", arg |-> \"" + arg + "\", dir |-> \"" +
                          short_of(s.config.project_dir) + "\", id |-> " + boolean(!s.vendor_session_id.empty()) +
                          ", held |-> \"" + short_of(s.vendor_session_dir) + "\", made |-> \"" +
                          (has ? held->second.dir : "-") + "\", hist |-> " + boolean(hist) + ", owed |-> " + boolean(owed) +
                          ", alive |-> " + boolean(s.driver_alive) + ", knows |-> " +
                          boolean(has ? held->second.knows : !hist) + ", lost |-> " + boolean(w.lost) + ", reached |-> " + boolean(w.reached) + ", refused |-> " +
                          boolean(has_id && s.vendor_session_id == w.refused) + "]");
    };
    const auto start = [&]() {
        if (w.snap().driver_alive) return;
        must(w.mgr->start_driver("7"), "start");
        w.report();
        record("start");
    };
    const auto set_dir = [&](const std::string& d) {
        if (short_of(w.snap().config.project_dir) == d) return;
        const bool ran = w.snap().driver_alive;
        SessionConfig c = w.snap().config;
        c.project_dir = dir_of(d);
        must(w.mgr->create_or_update_session(c), "set the directory");
        if (w.snap().driver_alive != ran) die("a running driver is started again, and no other");
        if (ran) w.report();
        record("dir", d);
    };
    // With no driver running, the prompt starts one: as often as the stand-in refuses the conversation (once).
    const auto send = [&]() {
        const bool ran = w.snap().driver_alive;
        const bool hist = !w.snap().transcript.empty();
        w.prompted = false;
        std::size_t answered = w.host.spawned_specs().size();
        must(w.mgr->submit_prompt("7", "Water them.", nullptr, false, w.now += 10), "prompt");
        for (; answered < w.host.spawned_specs().size(); ++answered) w.report();
        w.reached = w.prompted && w.snap().driver_alive && w.prompted_spawn == w.host.spawned_specs().size();
        if (!w.prompted) die("the prompt did not reach the harness");
        Held& h = w.harness[w.snap().vendor_session_id];
        w.lost = w.lost || (hist && !h.knows && !w.gave_summary);
        h.knows = h.knows || w.gave_summary || !hist;
        w.host.enqueue_stdout_all(R"({"type":"result","subtype":"success","is_error":false,"result":"ok","session_id":")" +
                                  w.snap().vendor_session_id + "\"}");
        for (int i = 0; i < 20 && w.snap().open_turn != 0; ++i) must(w.mgr->poll_session("7", 0, w.now += 10), "poll");
        if (w.snap().open_turn != 0) die("the turn did not end");
        record(ran ? "send" : "ask");
    };
    const auto stop = [&](bool server) {
        if (!w.snap().driver_alive) return;
        if (server) {
            w.mgr.reset();
            w.open();
        } else {
            w.host.inject_crash_all();
            for (int i = 0; i < 20 && w.snap().driver_alive; ++i) (void)w.mgr->poll_session("7", 0, w.now += 10);
        }
        if (w.snap().driver_alive) die("the driver did not end");
        record("stop");
    };
    const auto lose = [&]() {
        const auto at = w.harness.find(w.snap().vendor_session_id);
        if (w.snap().driver_alive || at == w.harness.end()) return;
        w.harness.erase(at);
        record("lose");
    };
    const auto clear = [&]() {
        must(w.mgr->clear_session_context("7"), "clear");
        record("clear");
    };

    record("init");
    walk::Random rnd(args.seed);
    start();
    send();
    set_dir("b");
    send();
    stop(false);
    if (args.seed % 2 == 0) lose();
    if (args.seed % 3 == 0) start();
    send();
    while (static_cast<int>(records.size()) - 1 < args.steps) {
        switch (rnd.below(11)) {
            case 0:
            case 1: set_dir(std::string(1, static_cast<char>('a' + rnd.below(3)))); break;
            case 2:
            case 3:
            case 4: start(); break;
            case 5: stop(false); break;
            case 6: stop(true); break;
            case 7: if (rnd.below(3) == 0) clear(); break;
            case 10: lose(); break;
            default: send(); break;
        }
    }
    w.mgr.reset();
    return walk::write(args.out, "VendorConversationTraceData", records, "") ? 0 : 1;
}

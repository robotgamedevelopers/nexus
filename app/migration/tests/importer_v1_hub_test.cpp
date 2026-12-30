// A server directory v1.0.80's own code wrote (v1_recorded/README.md, hub/), imported and released.
//
// hub/ is a server that died with three turns open, hub_stopped/ the same one stopped in the ordinary way.
//
//   mail       every message v1 sent is in v2 with its id, sender, session, recipient, time, what it answers, subject and words,
//              its real frame round them, before and after the release; in the bus when v1 had given it, returned when v1 gave it
//              back, held back when v1 held it or its AI had gone off duty before its driver read it
//   given again  after the release each driver has what v1's next start would give it, once and in order: the messages of the
//              turn that was cut (those of an ordinary stop v1 gives nobody again), what waited, the person's; the word of a cut
//   gone       a message in the open turn of an AI since taken off the roster is returned to its sender, and given to nobody
//   the rest   the off-duty AI's presence and note, the own work, both timers, the note with its file; the notices of ended
//              work of the drivers v1 did not see end; every session, the archived ones archived
#include "../importer.h"
#include "../importer_gate.h"
#include "importer_v1_fixture.h"

#include "../v1_json.h"

#include "../../bus/types.h"
#include "../../drivers/sessions.h"
#include "../../engine/jobs_store.h"
#include "../../store/fs.h"
#include "../../store/store.h"

#include <cstdio>
#include <filesystem>
#include <fstream>
#include <map>
#include <memory>
#include <set>
#include <sstream>
#include <string>
#include <vector>

namespace fs = std::filesystem;
using namespace nexus::app::migration;
namespace bus = nexus::app::bus;
namespace store = nexus::app::store;

namespace {

int failures = 0;

void check(bool cond, const std::string& what) {
    if (!cond) {
        std::fprintf(stderr, "CHECK failed: %s\n", what.c_str());
        ++failures;
    }
}

struct Sent {
    std::string id, from, to, state, reply, subject, body;
    std::uint64_t session = 0, at_ms = 0;
};

std::vector<Sent> sent_in(const std::string& path) {
    std::vector<Sent> out;
    std::ifstream in(path);
    for (std::string line; std::getline(in, line);) {
        std::vector<std::string> f;
        std::istringstream fields(line);
        for (std::string x; std::getline(fields, x, '\t');) f.push_back(x);
        check(f.size() == 9, "a line of sent.tsv has nine fields");
        if (f.size() != 9) continue;
        for (std::size_t at = 0; (at = f[8].find("\\n", at)) != std::string::npos; ++at) f[8].replace(at, 2, "\n");
        out.push_back({f[0], f[1], f[3], f[5], f[6], f[7], f[8], std::stoull(f[2]), std::stoull(f[4])});
    }
    return out;
}

struct Opened {
    std::unique_ptr<store::Fs> os = store::make_os_fs();
    std::unique_ptr<store::Store> st;
    explicit Opened(const std::string& to) {
        store::OpenOptions opts;
        opts.create_if_missing = false;
        check(store::Store::open(*os, to + "/store", opts, st).is_ok(), "the v2 store opens");
    }
};

// `gone`: an AI taken off the roster with a message in its open turn.
void mail(store::Store& st, const std::vector<Sent>& sent, bool released, const std::string& gone = {}) {
    const std::string when = released ? "released" : "imported";
    std::map<std::string, std::pair<std::string, bus::BusMessage>> have;
    std::size_t records = 0;
    for (const char* kind : {"bus.msg", kV1GatedMailKind}) {
        for (const auto& r : st.list(kind)) {
            ++records;
            bus::BusMessage m;
            check(bus::decode_message(std::string(r.value.begin(), r.value.end()), m).ok, "a message decodes");
            have[m.upstream_id.empty() ? m.id : m.upstream_id] = {kind, m};
        }
    }
    check(records == sent.size(), when + ": each message is there once (" + std::to_string(records) + ")");
    for (const Sent& s : sent) {
        const auto it = have.find(s.id);
        check(it != have.end(), when + ": " + s.id + " is there");
        if (it == have.end()) continue;
        const auto& [kind, m] = it->second;
        check(m.from_ai == s.from && m.from_session == s.session && m.to_ai == s.to && m.reply_to == s.reply,
              when + ": " + s.id + " is " + s.from + "'s, to " + s.to);
        check(m.sent_at_ms == s.at_ms / 1000 * 1000, when + ": " + s.id + " was sent when it was");
        check(m.subject == s.subject && m.body == s.body, when + ": " + s.id + " says what it said: " + m.subject + ": " + m.body);
        const auto frame = m.prompt.find("\nWhat " + s.from + " wrote is between the two lines \"--- ");
        check(frame != std::string::npos && m.prompt.find("\nSubject: " + s.subject + "\n\n" + s.body + "\n--- ", frame) != std::string::npos,
              when + ": " + s.id + " is in v1's own frame");
        // dogwood went off duty while a message waited in its driver
        const bool kept_back = s.state == "held" || (s.state == "waiting" && s.to == "dogwood");
        check(kind == (kept_back && !released ? kV1GatedMailKind : "bus.msg"), when + ": " + s.id + " (" + s.state + ") is in " + kind);
        check(m.stage == (kept_back              ? bus::MessageStage::Queued
                          : s.state == "returned" || (s.state == "turn" && s.to == gone) ? bus::MessageStage::Returned
                                                  : bus::MessageStage::Delivered),
              when + ": " + s.id + " (" + s.state + ") has the stage of it");
    }
}

using Snapshot = nexus::app::drivers::SessionSnapshot;

Snapshot session(store::Store& st, std::uint64_t id) {
    store::Record rec;
    Snapshot s;
    check(st.get_into(nexus::app::drivers::DriverSessionManager::kSessionKind, std::to_string(id), rec) &&
              nexus::app::drivers::decode_session_record(store::ByteSpan(rec.value), s).is_ok(),
          "session " + std::to_string(id) + " reads");
    return s;
}

// The driver's queue: each prompt's subject, or its own words when it has none; "+" when it says it is given again.
// What v1's own supervisor puts first for an AI that was working when it ended (supervisor.cpp:179-185).
constexpr const char* kGoOn = "The session was interrupted. Please continue";

std::string queue_of(const Snapshot& s) {
    std::string out;
    for (const auto& p : s.queue) {
        const auto at = p.text.find("\nSubject: ");
        out += (out.empty() ? "" : ", ") +
               (at == std::string::npos ? p.text : p.text.substr(at + 10, p.text.find('\n', at + 10) - at - 10)) +
               (p.text.find("\n\n(From nexus: ") == std::string::npos ? "" : "+");
    }
    return out;
}

struct Run {
    std::string base, v1, to;
    ImportReport rep;
    Run(const std::string& recorded, const std::string& name) : base((fs::current_path() / name).string()), v1(base + "/v1"), to(base + "/v2") {
        fs::remove_all(base);
        fs::create_directories(base + "/home");
        fs::copy(recorded + "/v1", v1, fs::copy_options::recursive);
    }
    ~Run() { fs::remove_all(base); }
    Run(const Run&) = delete;
    Run& operator=(const Run&) = delete;
    bool import() {
        ImportOptions o;
        o.from = v1;
        o.to = to;
        o.home_dir = base + "/home";
        const Status st = run_import(o, rep);
        check(st.ok(), "the import succeeds: " + st.message);
        return st.ok();
    }
    GateReport release() const {
        GateOptions g;
        g.from = v1;
        g.to = to;
        GateReport gate;
        const Status rs = release_v1_gate(g, gate);
        check(rs.ok(), "the release succeeds: " + rs.message);
        return gate;
    }
};

void whole(const std::string& recorded, bool stopped) {
    const std::string how = stopped ? "stopped: " : "died: ";
    const auto sent = sent_in(recorded + "/sent.tsv");
    check(sent.size() == 14, "fourteen messages were sent");
    Run run(recorded, stopped ? "v1-hub-stopped" : "v1-hub");
    if (!run.import()) return;
    {
        Opened v2(run.to);
        mail(*v2.st, sent, false);
        store::Record rec;
        bus::BusState meta;
        check(v2.st->get_into("bus.meta", "state", rec) &&
                  bus::decode_meta(std::string(rec.value.begin(), rec.value.end()), meta).ok,
              "the registry decodes");
        check(meta.sessions.size() == 13 && meta.next_session_id == 14, "thirteen sessions");
        std::set<std::uint64_t> shown;
        for (const auto& [uid, id] : meta.continuing_sessions) shown.insert(id);
        check(shown == std::set<std::uint64_t>{1, 4, 6, 9, 11, 13}, "each AI goes on in the first conversation it has open");
        std::size_t archived = 0;
        for (const auto& s : meta.sessions) archived += s.archived ? 1 : 0;
        check(archived == 3, "three are archived");
        check(meta.stopped.count("elm") == 1 && meta.stopped.size() == 1, "elm is stopped");
        check(meta.presences.size() == 1 && meta.presences.count("dogwood") == 1 &&
                  meta.presences["dogwood"].duty == bus::Duty::Off && meta.presences["dogwood"].note == "reading by the pond",
              "dogwood is off duty, with its note");
        std::uint64_t next = 0;
        std::vector<nexus::app::jobs::OwnedEntry> owned;
        check(nexus::app::engine::A2OwnedStore(*v2.st).load(next, owned).ok() && owned.size() == 1 && next == 2 &&
                  owned[0].owner == "alder" && owned[0].what == "The kiln is firing" &&
                  owned[0].how_to_stop == "turn the red valve" && owned[0].until_unix > owned[0].declared_unix,
              "alder's own work");
        std::set<std::string> timers, notes;
        for (const auto& r : v2.st->list(kV1GatedWakeKind)) {
            bus::ScheduledWake w;
            check(bus::decode_wake(std::string(r.value.begin(), r.value.end()), w).ok, "a timer decodes");
            timers.insert(w.author_ai + " to " + w.target_ai + ", " + w.subject + ": " + w.body + (w.every_ms == 3600000 ? " (hourly)" : ""));
        }
        check(timers == std::set<std::string>{"alder to alder, Water the beans: Check the soil first. (hourly)",
                                              "birch to alder, Fence: Is the paint dry?"},
              "the timers");
        for (const auto& r : v2.st->list("bus.board")) {
            bus::BoardNote n;
            check(bus::decode_board_note(std::string(r.value.begin(), r.value.end()), n).ok, "a note decodes");
            notes.insert(n.author_ai + ": " + n.text + (n.files.empty() ? "" : " with " + n.files[0].name) +
                         (n.taken_by.empty() ? "" : ", taken by " + n.taken_by));
        }
        check(notes == std::set<std::string>{"alder: Seeds to buy this week. with seeds.txt",
                                             "birch: Take the ladder back., taken by alder"} &&
                  v2.st->list("bus.board_attachment").size() == 1,
              "the notes and the file");
        // Dead without ending its drivers, as in a loss of power, v1's next start tells each conversation whose driver ran that
        // nobody saw it end (the archived three as well, were they opened again: v1 takes no word of a closed one). Stopped, it
        // saw them end: the archived three are left, and fir, whose driver was cut before.
        const auto ended = v2.st->list(kV1GatedEndedWorkKind);
        check(ended.size() == (stopped ? 4 : 12),
              how + "each unseen end's notice is held back (" + std::to_string(ended.size()) + ")");
        for (const auto& r : ended) {
            check(std::string(r.value.begin(), r.value.end()).find("nexus did not see that driver end") != std::string::npos,
                  "session " + r.key + "'s says so");
        }
        for (const std::uint64_t id : {1, 4, 6, 9}) {
            check(session(*v2.st, id).queue.empty(), "nothing is given before the release");
        }
    }
    const GateReport gate = run.release();
    // The open turns of birch, cedar and dogwood. An ordinary stop ends them itself: their AIs are told they were interrupted.
    check(gate.open_turns == (stopped ? 0 : 3) && gate.interrupted == (stopped ? 3 : 0) && gate.wakes == 2 &&
              gate.held_messages == 4 && gate.person_prompts == 1 && gate.ended_work == (stopped ? 4 : 12),
          how + "what the release gives: " + std::to_string(gate.open_turns) + " turns, " + std::to_string(gate.interrupted) +
              " interrupted, " + std::to_string(gate.held_messages) + " held, " + std::to_string(gate.ended_work) + " notices");
    Opened v2(run.to);
    mail(*v2.st, sent, true);
    const auto cut = [&](std::uint64_t id) {
        const Snapshot s = session(*v2.st, id);
        return s.return_owed == 1 && s.open_turn == 0 && s.last_return_notice.find("RETURNED: nexus-server restarted") != std::string::npos;
    };
    check(cut(4) && cut(6) && cut(9) && !cut(1), how + "the three are told of the cut");
    // v1 gives a message of a cut turn again after it died, and not after it was stopped (Supervisor::shutdown)
    check(queue_of(session(*v2.st, 4)) == std::string(kGoOn) + (stopped ? "" : ", The tin+"), how + "birch's driver: " + queue_of(session(*v2.st, 4)));
    check(queue_of(session(*v2.st, 6)) == std::string(kGoOn) + ", The spade, Then sow the carrots.", how + "cedar's: " + queue_of(session(*v2.st, 6)));
    check(queue_of(session(*v2.st, 9)) == kGoOn, how + "no message for dogwood, which is off duty: " + queue_of(session(*v2.st, 9)));
    for (std::uint64_t id = 1; id <= 13; ++id) {
        std::set<std::string> shown;
        for (const auto& e : session(*v2.st, id).transcript) {
            check(!(e.kind == Snapshot::TranscriptItem::Kind::UserPrompt && e.peer), how + "no message is a prompt: " + e.text);
            if (e.kind == Snapshot::TranscriptItem::Kind::Bus) {
                check(shown.insert(e.text).second, how + "session " + std::to_string(id) + " shows a message once");
            }
        }
    }
}

// birch is taken off the roster while v1 is down, with "The tin" in its open turn.
void gone(const std::string& recorded) {
    Run run(recorded, "v1-hub-gone");
    const std::string path = run.v1 + "/nexus-config/ais.json";
    std::ostringstream text;
    text << std::ifstream(path).rdbuf();
    JsonValue doc;
    check(parse_json(text.str(), doc).ok(), "ais.json parses");
    for (auto& [name, ais] : doc.obj) {
        if (name != "ais") continue;
        for (std::size_t i = 0; i < ais.arr.size(); ++i) {
            const JsonValue* n = ais.arr[i].find("name");
            if (n != nullptr && n->s == "birch") ais.arr.erase(ais.arr.begin() + static_cast<std::ptrdiff_t>(i--));
        }
    }
    std::ofstream(path) << encode_json_canonical(doc) << "\n";
    if (!run.import()) return;
    std::string said;
    for (const auto& [kind, line] : run.rep.notices) {
        if (kind == "bus_messages") said += line + "\n";
    }
    check(said.find("1 message in a turn of birch") != std::string::npos, "the notice names birch: " + said);
    const auto sent = sent_in(recorded + "/sent.tsv");
    {
        Opened v2(run.to);
        mail(*v2.st, sent, false, "birch");
    }
    (void)run.release();
    Opened v2(run.to);
    mail(*v2.st, sent, true, "birch");
    check(queue_of(session(*v2.st, 4)) == kGoOn, "it is given to nobody: " + queue_of(session(*v2.st, 4)));
}

}  // namespace

int main(int argc, char** argv) {
    if (argc != 2) return 2;
    const std::string recorded = argv[1];
    whole(recorded + "/hub", false);
    whole(recorded + "/hub_stopped", true);
    gone(recorded + "/hub");
    if (failures != 0) {
        std::fprintf(stderr, "app_migration_importer_v1_hub_test: %d check(s) failed\n", failures);
        return 1;
    }
    std::printf("app_migration_importer_v1_hub_test: all checks passed\n");
    return 0;
}

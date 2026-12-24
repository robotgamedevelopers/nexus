// A server directory v1.0.80's own code wrote (v1_recorded/README.md, hub/), imported and released.
//
//   mail       every message v1 sent is in v2 with its id, sender, session, recipient, time, what it answers, subject and words,
//              its real frame round them, before and after the release; in the bus when v1 had given it, returned when v1 gave it
//              back, held back when v1 held it or its AI had gone off duty before its driver read it
//   the rest   the off-duty AI's presence and note, the own work, both timers, the note with its file; the notices of ended
//              work of the drivers v1 did not see end; every session, the archived ones archived
#include "../importer.h"
#include "../importer_gate.h"
#include "importer_v1_fixture.h"

#include "../../bus/types.h"
#include "../../engine/jobs_store.h"
#include "../../store/fs.h"
#include "../../store/store.h"

#include <cstdio>
#include <filesystem>
#include <fstream>
#include <map>
#include <memory>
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

void mail(store::Store& st, const std::vector<Sent>& sent, bool released) {
    const std::string when = released ? "released" : "imported";
    std::map<std::string, std::pair<std::string, bus::BusMessage>> have;
    for (const char* kind : {"bus.msg", kV1GatedMailKind}) {
        for (const auto& r : st.list(kind)) {
            bus::BusMessage m;
            check(bus::decode_message(std::string(r.value.begin(), r.value.end()), m).ok, "a message decodes");
            have[m.upstream_id.empty() ? m.id : m.upstream_id] = {kind, m};
        }
    }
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
                          : s.state == "returned" ? bus::MessageStage::Returned
                                                  : bus::MessageStage::Delivered),
              when + ": " + s.id + " (" + s.state + ") has the stage of it");
    }
}

}  // namespace

int main(int argc, char** argv) {
    if (argc != 2) return 2;
    const std::string base = (fs::current_path() / "v1-hub").string(), v1 = base + "/v1", to = base + "/v2";
    fs::remove_all(base);
    fs::create_directories(base + "/home");
    fs::copy(std::string(argv[1]) + "/v1", v1, fs::copy_options::recursive);
    const auto sent = sent_in(std::string(argv[1]) + "/sent.tsv");
    check(sent.size() == 14, "fourteen messages were sent");

    ImportOptions o;
    o.from = v1;
    o.to = to;
    o.home_dir = base + "/home";
    ImportReport rep;
    const Status st = run_import(o, rep);
    check(st.ok(), "the import succeeds: " + st.message);
    if (st.ok()) {
        {
            Opened v2(to);
            mail(*v2.st, sent, false);
            store::Record rec;
            bus::BusState meta;
            check(v2.st->get_into("bus.meta", "state", rec) &&
                      bus::decode_meta(std::string(rec.value.begin(), rec.value.end()), meta).ok,
                  "the registry decodes");
            check(meta.sessions.size() == 13 && meta.next_session_id == 14, "thirteen sessions");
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
            check(v2.st->list(kV1GatedWakeKind).size() == 2 && v2.st->list("bus.board").size() == 2 &&
                      v2.st->list("bus.board_attachment").size() == 1,
                  "the timers, the notes and the file");
            // v1 went without ending its drivers, as in a loss of power: its next start would tell each conversation whose driver
            // ran that nobody saw it end (the archived three as well, were they opened again: v1 takes no word of a closed one).
            const auto ended = v2.st->list(kV1GatedEndedWorkKind);
            check(ended.size() == 12, "each running driver's notice of ended work is held back (" + std::to_string(ended.size()) + ")");
            for (const auto& r : ended) {
                check(std::string(r.value.begin(), r.value.end()).find("nexus did not see that driver end") != std::string::npos,
                      "session " + r.key + "'s says so");
            }
        }
        GateOptions g;
        g.from = v1;
        g.to = to;
        GateReport gate;
        const Status rs = release_v1_gate(g, gate);
        check(rs.ok(), "the release succeeds: " + rs.message);
        check(gate.open_turns == 3 && gate.wakes == 2 && gate.held_messages == 4 && gate.person_prompts == 1,
              "three turns cut, two wakes, four messages held, one prompt of the person's");
        Opened v2(to);
        mail(*v2.st, sent, true);
    }
    fs::remove_all(base);
    if (failures != 0) {
        std::fprintf(stderr, "app_migration_importer_v1_hub_test: %d check(s) failed\n", failures);
        return 1;
    }
    std::printf("app_migration_importer_v1_hub_test: all checks passed\n");
    return 0;
}

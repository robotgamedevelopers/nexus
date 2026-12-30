// What an AI was in v1 beside its sessions, in v2's own records (row 5.3): the kinds duty, ended_work, own_work, credits
// and session_facts, on the made-up v1 of importer_v1_fixture.h make_v1_whole. Read back with v2's own readers.
//
//   whole       the last presence each AI set is in the bus's registry; the ledger holds what is held, not what was
//               released, and gives no id v1 gave; the book has the account; the notices of ended work are held back in v1's
//               words, the unconfirmed one marked repeated with its newer line, the unseen driver's with v1's line; what
//               v2 cannot read yet is kept and named, no text of it in a notice
//   released    the gate puts the notices of ended work in the bus, Queued, and touches the rest of it no more
//   bare        a v1 with a presence and a declaration and no session at all
//   none        a v1 with none of it: every kind counts 0, no store is made, no notice
#include "../importer.h"
#include "../importer_gate.h"
#include "../importer_v1_state.h"
#include "importer_v1_fixture.h"

#include "../../bus/types.h"
#include "../../drivers/credits.h"
#include "../../drivers/sessions.h"
#include "../../engine/jobs_store.h"
#include "../../store/fs.h"
#include "../../store/schema.h"
#include "../../store/store.h"

#include <algorithm>
#include <cstdio>
#include <filesystem>
#include <memory>
#include <string>
#include <vector>

#include <stdlib.h>
#include <unistd.h>

namespace fs = std::filesystem;
using namespace nexus::app::migration;
using namespace nexus::app::migration::testing;
namespace bus = nexus::app::bus;
namespace drivers = nexus::app::drivers;
namespace jobs = nexus::app::jobs;
namespace store = nexus::app::store;

namespace {

int failures = 0;

void check(bool cond, const std::string& what) {
    if (!cond) {
        std::fprintf(stderr, "CHECK failed: %s\n", what.c_str());
        ++failures;
    }
}

struct TempDir {
    std::string path;
    TempDir() {
        std::string tmpl = (fs::current_path() / "ai-state-XXXXXX").string();
        if (char* made = ::mkdtemp(tmpl.data())) path = made;
    }
    ~TempDir() {
        std::error_code ec;
        if (!path.empty()) fs::remove_all(path, ec);
    }
    TempDir(const TempDir&) = delete;
    TempDir& operator=(const TempDir&) = delete;
};

Status import(const std::string& from, const std::string& to, ImportReport& rep) {
    ImportOptions o;
    o.from = from;
    o.to = to;
    o.home_dir = from + "-home";  // a release needs an import given one
    fs::create_directories(o.home_dir);
    return run_import(o, rep);
}

std::uint64_t count_of(const ImportReport& rep, const std::string& kind) {
    for (const auto& [name, tally] : rep.kinds) {
        if (name == kind) return tally.count;
    }
    check(false, "the report has the kind " + kind);
    return 0;
}

std::string notices_of(const ImportReport& rep, const std::string& kind) {
    std::string all;
    for (const auto& [name, line] : rep.notices) {
        if (name == kind) all += line + "\n";
    }
    return all;
}

struct Opened {
    std::unique_ptr<store::Fs> os = store::make_os_fs();
    std::unique_ptr<store::Store> st;
    explicit Opened(const std::string& to) { open(to); }
    void open(const std::string& to) {
        store::OpenOptions opts;
        opts.create_if_missing = false;
        check(store::Store::open(*os, to + "/store", opts, st).is_ok(), "the v2 store opens");
    }
    bus::BusState meta() const {
        store::Record rec;
        bus::BusState s;
        check(st->get_into("bus.meta", "state", rec) &&
                  bus::decode_meta(std::string(rec.value.begin(), rec.value.end()), s).ok,
              "the registry decodes");
        return s;
    }
    // The notice of ended work held back for a session.
    std::string ended(const std::string& id) const {
        store::Record rec;
        drivers::EndedWorkNotice n;
        if (!st->get_into(kV1GatedEndedWorkKind, id, rec) || !decode_ended_work(store::ByteSpan(rec.value), n)) return {};
        const std::string block = n.block();  // "[...]" and an empty line
        return block.size() < 4 ? block : block.substr(1, block.size() - 4);
    }
    drivers::SessionSnapshot session(const std::string& id) const {
        store::Record rec;
        drivers::SessionSnapshot s;
        check(st->get_into(drivers::DriverSessionManager::kSessionKind, id, rec) &&
                  drivers::decode_session_record(store::ByteSpan(rec.value), s).is_ok(),
              "a session's record decodes");
        return s;
    }
};

void whole() {
    TempDir t;
    const std::string v1 = t.path + "/v1", to = t.path + "/v2";
    V1StoreState whole_state = fixture_store_whole();
    whole_state.raw_applied["nexus:fresh:1:" + std::to_string(kT0 + 1600)] = 1;  // its session was cleared after they were made
    make_v1_whole(v1, whole_state);
    ImportReport rep;
    const Status st = import(v1, to, rep);
    check(st.ok(), "the import succeeds: " + st.message);
    if (!st.ok()) return;
    check(count_of(rep, "duty") == 2 && count_of(rep, "ended_work") == 2 && count_of(rep, "own_work") == 3 &&
              count_of(rep, "credits") == 1 && count_of(rep, "session_facts") == 5,
          "each kind counts what the made-up v1 has of it");
    {
        Opened v2(to);
        const bus::BusState meta = v2.meta();
        bus::Presence alder;
        alder.duty = bus::Duty::Off;
        alder.since_ms = kT0 + 2;
        alder.until_ms = kT0 + 5 * kHourMs;
        alder.note = kFixtureDutyNote;
        alder.generation = 2;
        check(meta.presences.size() == 2 && meta.presences.count("alder") == 1 && meta.presences.at("alder") == alder,
              "alder is off duty as it last said, not as it said before");
        check(meta.presences.count("birch") == 1 && meta.presences.at("birch").duty == bus::Duty::Available,
              "birch is available");
        check(meta.sessions.size() == 3 && meta.next_session_id == 4, "and the registry is otherwise as it was");

        std::uint64_t next = 0;
        std::vector<jobs::OwnedEntry> owned;
        check(nexus::app::engine::A2OwnedStore(*v2.st).load(next, owned).ok() && owned.size() == 3 && next == 4,
              "the ledger holds three, and its next id is past the released own-3");
        bool kiln = false, let_go = false;
        for (const auto& o : owned) {
            kiln = kiln || (o.owner == "alder" && o.id == "own-1" && o.what == "The kiln is firing" &&
                            o.how_to_stop == "turn the red valve" && o.session == 1 &&
                            o.declared_unix == static_cast<std::int64_t>((kT0 + 1500) / 1000) &&
                            o.until_unix == static_cast<std::int64_t>((kT0 + kHourMs) / 1000));
            let_go = let_go || o.id == "own-3";
        }
        check(kiln && !let_go, "each with its words and times; the released one is not held");
        check(v2.session("1").declared_before == 4 && v2.session("2").declared_before == 0,
              "alder's session was cleared after they were made, so they hold its cursor blue no more");

        check(drivers::CreditsBook::until(*v2.st, "acct-north", 1) == kFixtureCreditsBackS &&
                  drivers::CreditsBook::until(*v2.st, "acct-north", kFixtureCreditsBackS) == 0,
              "the account is out of credits until the time v1 had");

        const std::string a = v2.ended("1"), b = v2.ended("2");
        check(v2.st->list(kV1GatedEndedWorkKind).size() == 2 && v2.session("1").return_owed == 0,
              "both notices of ended work are held back");
        {
            check(a == "nexus: notice ended-work-2, what became of your previous driver's background work; possibly "
                            "repeated (nexus restarted before it was confirmed). nexus started none of it again for you, and "
                            "reading this starts nothing; start again only what you still need, after checking that it is not "
                            "still running:\n- sh (pid 41): ended: nexus asked it to stop at 2026-09-21T13:00:00Z, and it was gone at 2026-09-21T13:00:05Z "
                            "(an update: newer evidence than an earlier notice gave)\n- sleep (pid 42): finished on its own "
                            "before 2026-09-21T13:00:00Z",
                  "alder's in v1's words: " + a);
            check(b.find("ended-work-3, ") != std::string::npos &&
                      b.find("\n- your previous driver, and the background programs") != std::string::npos,
                  "birch's driver nobody saw end: " + b);
        }

        store::Record rec;
        store::SchemaVersion v;
        store::AdditiveRecordView f;
        check(v2.st->get_into(kV1SessionFactsKind, "1", rec) &&
                  store::AdditiveRecordView::parse(store::ByteSpan(rec.value), v, f).is_ok() &&
                  f.str(0).value_or("") == kFixtureGoal && f.u64(1).value_or(0) == kT0 + kHourMs,
              "alder's goal is kept");
        check(v2.st->get_into(kV1SessionFactsKind, "3", rec) &&
                  store::AdditiveRecordView::parse(store::ByteSpan(rec.value), v, f).is_ok() &&
                  f.str(4).value_or("") == "seed count" && f.u64(6).value_or(0) == kT0 - 86'400'000ull,
              "the archived session's name and when it was archived");
        check(v2.st->get_into("session_name", "3", rec) && std::string(rec.value.begin(), rec.value.end()) == "old-work",
              "the name the person gave it, where v2's session menu reads one");
        check(v2.st->get_into(kV1NotesOffKind, "alder", rec) &&
                  store::AdditiveRecordView::parse(store::ByteSpan(rec.value), v, f).is_ok() && f.u64(0).value_or(0) == 2 &&
                  f.str(1).value_or("") == "credits-low" && f.str(2).value_or("") == "working",
              "the kinds of friend notes alder has off, not the one it turned on again");
    }
    const std::string said = notices_of(rep, "session_facts");
    check(said == "when 1 archived session was put away is kept, and v2 does not show it\n" || said == "when 1 archived session was put away is kept, and v2 does not show it",
          "and only what v2 does not read is said: " + said);
    check(notices_of(rep, "own_work").empty(), "of the ledger, which nexus_own reads, nothing: " + notices_of(rep, "own_work"));
    check(said.find(kFixtureGoal) == std::string::npos, "without the goal's text");

    // released, birch's driver having been started on the import by a v2 that was killed
    {
        Opened v2(to);
        store::Record rec;
        check(v2.st->get_into(drivers::DriverSessionManager::kSessionKind, "2", rec), "birch's record is there");
        auto s = v2.session("2");
        s.durable_live = true;
        s.return_carried = true;
        check(v2.st->transact([&](store::Transaction& tx) {
                  return tx.put(rec.kind, rec.key, drivers::encode_session_record(s), rec.schema);
              }).is_ok() && v2.st->close().is_ok(), "and is changed");
    }
    GateOptions g;
    g.from = v1;
    g.to = to;
    GateReport released;
    const Status rs = release_v1_gate(g, released);
    check(rs.ok() && released.held_messages == 3 && released.ended_work == 2,
          "the release puts the mail held for alder and what its driver had not read in the bus, and gives both notices: " +
              rs.message);
    Opened v2(to);
    check(v2.st->list(kV1GatedEndedWorkKind).empty() && v2.st->list(kV1GatedMailKind).empty(), "nothing is held back");
    for (const char* id : {"1", "2"}) {
        const auto s = v2.session(id);
        check(s.return_owed == 1 && s.open_turn == 0 && !s.driver_down && !s.durable_live && !s.return_carried &&
                  s.last_return_notice.rfind("RETURNED: nexus-server restarted", 0) == 0,
              std::string("session ") + id + " is owed the word of its cut turn: " + s.last_return_notice);
        check(s.ended.owed() && s.ended.block().rfind("[nexus: notice ended-work-", 0) == 0,
              std::string("session ") + id + " is owed its notice, which nexus_own lists: " + s.ended.block());
    }
    check(v2.st->close().is_ok(), "the store closes");
    v2.st.reset();
    GateReport again;
    const Status twice = release_v1_gate(g, again);
    check(twice.ok() && again.ended_work == 0 && again.held_messages == 0 && again.sessions == 0, "a second release finds nothing");
    v2.open(to);
    check(v2.session("1").return_owed == 1, "and owes no notice twice");
    const auto alder = v2.session("1");
    // v1 tells every AI its stop cut at work to go on, off duty or not (supervisor.cpp:179-185); messages wait for its return.
    check(alder.queue.size() == 2 && alder.queue[0].text == kV1InterruptedPrompt && alder.queue[0].is_wake && !alder.queue[1].is_peer,
          "alder, off duty, has the word to go on and the person's prompt in its queue, and no message");
    for (const char* id : {kDutyWaitingId, kDutyTurnMailId, kHeldMessageId}) {
        store::Record msg;
        bus::BusMessage m;
        const bool got = v2.st->get_into("bus.msg", id, msg) &&
                         bus::decode_message(std::string(msg.value.begin(), msg.value.end()), m).ok;
        check(got && m.stage == bus::MessageStage::Queued && m.to_session == 1, std::string(id) + " waits in the bus");
        check((m.prompt.find("this message is given to you again") != std::string::npos) == (id == std::string(kDutyTurnMailId)),
              "the one of the cut turn says it is given again");
        check(std::none_of(alder.transcript.begin(), alder.transcript.end(),
                           [&](const auto& x) { return x.text.find(m.body) != std::string::npos; }),
              "and its entry is written when it is given");
    }
    check(v2.meta().presences.at("alder").duty == bus::Duty::Off, "alder is still off duty");
}

void bare() {
    TempDir t;
    const std::string v1 = t.path + "/v1", to = t.path + "/v2";
    V1StoreState st;
    V1Presence p;
    p.duty = 2;
    p.since_ms = kT0;
    st.raw_applied[encode_v1_duty_key("Alder", 1, p)] = 1;
    V1Ownership o;
    o.id = "own-7";
    o.what = "A long walk";
    st.raw_applied[encode_v1_own_key("Alder", o)] = 2;
    o.id = "own-5";
    o.what = "nexus_ssh job 0123456789abcdef on shed-2: paint --all";
    st.raw_applied[encode_v1_own_key("Alder", o)] = 1;
    p.duty = 0;
    st.raw_applied[encode_v1_duty_key("alder", 1, p)] = 1;  // a name it had before: the roster's own is Alder
    std::string ais = fixture_ais();
    ais.replace(ais.find("alder"), 5, "Alder");
    fixture_put(v1 + "/nexus-config/accounts.json", fixture_accounts());
    fixture_put(v1 + "/nexus-config/ais.json", ais);
    const auto snap = encode_v1_snapshot_file(1, encode_v1_snapshot_payload(st));
    fixture_put(v1 + "/store/snapshot", std::string(snap.begin(), snap.end()));
    fixture_put(v1 + "/store/log", "");
    ImportReport rep;
    const Status done = import(v1, to, rep);
    check(done.ok() && count_of(rep, "duty") == 1 && count_of(rep, "own_work") == 1, "the import succeeds: " + done.message);
    if (!done.ok()) return;
    Opened v2(to);
    check(v2.meta().presences.count("alder") == 1 && v2.meta().presences.at("alder").duty == bus::Duty::Off,
          "a presence is under the AI's name as the bus folds it, and is the roster's AI's");
    std::uint64_t next = 0;
    std::vector<jobs::OwnedEntry> owned;
    check(nexus::app::engine::A2OwnedStore(*v2.st).load(next, owned).ok() && next == 8,
          "a released declaration still keeps its id from being given again");
    check(owned.size() == 1 && owned[0].ssh_job == "0123456789abcdef" && owned[0].ssh_host == "shed-2",
          "a job of nexus_ssh is known as one, so that its end releases it");
}

void none() {
    TempDir t;
    const std::string v1 = t.path + "/v1", to = t.path + "/v2";
    fixture_put(v1 + "/nexus-config/accounts.json", fixture_accounts());
    fixture_put(v1 + "/nexus-config/ais.json", fixture_ais());
    ImportReport rep;
    check(import(v1, to, rep).ok(), "the import succeeds");
    for (const char* kind : {"duty", "ended_work", "own_work", "credits", "session_facts"}) {
        check(count_of(rep, kind) == 0 && notices_of(rep, kind).empty(), std::string(kind) + " has nothing to say");
    }
    check(!fs::exists(to + "/store"), "and no store is made for it");
}

}  // namespace

int main() {
    whole();
    bare();
    none();
    if (failures != 0) {
        std::fprintf(stderr, "app_migration_importer_ai_state_test: %d check(s) failed\n", failures);
        return 1;
    }
    std::printf("app_migration_importer_ai_state_test: all checks passed\n");
    return 0;
}

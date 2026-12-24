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
#include "importer_v1_fixture.h"

#include "../../bus/types.h"
#include "../../drivers/credits.h"
#include "../../engine/jobs_store.h"
#include "../../store/fs.h"
#include "../../store/schema.h"
#include "../../store/store.h"

#include <cstdio>
#include <filesystem>
#include <memory>
#include <string>
#include <vector>

#include <stdlib.h>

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
    explicit Opened(const std::string& to) {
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
    // The messages from nexus itself under `kind`.
    std::vector<bus::BusMessage> from_nexus(const std::string& kind) const {
        std::vector<bus::BusMessage> out;
        for (const auto& r : st->list(kind)) {
            bus::BusMessage m;
            check(bus::decode_message(std::string(r.value.begin(), r.value.end()), m).ok, "a message decodes");
            if (m.from_ai == "nexus") out.push_back(std::move(m));
        }
        return out;
    }
};

void whole() {
    TempDir t;
    const std::string v1 = t.path + "/v1", to = t.path + "/v2";
    make_v1_whole(v1);
    ImportReport rep;
    const Status st = import(v1, to, rep);
    check(st.ok(), "the import succeeds: " + st.message);
    if (!st.ok()) return;
    check(count_of(rep, "duty") == 2 && count_of(rep, "ended_work") == 2 && count_of(rep, "own_work") == 3 &&
              count_of(rep, "credits") == 1 && count_of(rep, "session_facts") == 4,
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
                            o.how_to_stop == "turn the red valve" &&
                            o.declared_unix == static_cast<std::int64_t>((kT0 + 1500) / 1000) &&
                            o.until_unix == static_cast<std::int64_t>((kT0 + kHourMs) / 1000));
            let_go = let_go || o.id == "own-3";
        }
        check(kiln && !let_go, "each with its words and times; the released one is not held");

        check(drivers::CreditsBook::until(*v2.st, "acct-north", 1) == kFixtureCreditsBackS &&
                  drivers::CreditsBook::until(*v2.st, "acct-north", kFixtureCreditsBackS) == 0,
              "the account is out of credits until the time v1 had");

        const auto owed = v2.from_nexus(kV1GatedMailKind);
        check(owed.size() == 2 && v2.from_nexus("bus.msg").empty(), "both notices of ended work are held back");
        if (owed.size() == 2) {
            const bus::BusMessage& a = owed[0].to_session == 1 ? owed[0] : owed[1];
            const bus::BusMessage& b = owed[0].to_session == 1 ? owed[1] : owed[0];
            check(a.body == "[nexus: notice ended-work-2, what became of your previous driver's background work; possibly "
                            "repeated (nexus restarted before it was confirmed). nexus started none of it again for you, and "
                            "reading this starts nothing; start again only what you still need, after checking that it is not "
                            "still running:\n- sh (pid 41): nexus asked it to stop, and it was gone at 2026-09-21T13:00:05Z "
                            "(an update: newer evidence than an earlier notice gave)\n- sleep (pid 42): finished on its own "
                            "before 2026-09-21T13:00:00Z]",
                  "alder's in v1's words: " + a.body);
            check(b.to_session == 2 && b.to_ai == "birch" &&
                      b.body.find("ended-work-3, ") != std::string::npos &&
                      b.body.find("\n- your previous driver, and the background programs") != std::string::npos,
                  "birch's driver nobody saw end: " + b.body);
            check(a.seq != b.seq && a.seq < meta.next_seq && b.seq < meta.next_seq && a.id != b.id, "each its own seq and id");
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
        check(v2.st->get_into(kV1NotesOffKind, "alder", rec) &&
                  store::AdditiveRecordView::parse(store::ByteSpan(rec.value), v, f).is_ok() && f.u64(0).value_or(0) == 2 &&
                  f.str(1).value_or("") == "credits-low" && f.str(2).value_or("") == "working",
              "the kinds of friend notes alder has off, not the one it turned on again");
    }
    const std::string said = notices_of(rep, "session_facts");
    check(said.find("goal of 1 ") != std::string::npos && said.find("1 AI has turned off") != std::string::npos,
          "and the receipt says v2 reads neither: " + said);
    check(said.find(kFixtureGoal) == std::string::npos, "without the goal's text");

    // released
    GateOptions g;
    g.from = v1;
    g.to = to;
    GateReport released;
    const Status rs = release_v1_gate(g, released);
    check(rs.ok() && released.held_messages == 3, "the release puts the held mail and both notices in the bus: " + rs.message);
    Opened v2(to);
    const auto given = v2.from_nexus("bus.msg");
    check(given.size() == 2 && given[0].stage == bus::MessageStage::Queued && given[1].stage == bus::MessageStage::Queued &&
              v2.from_nexus(kV1GatedMailKind).empty(),
          "Queued, as any mail, and held back no more");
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
    const auto snap = encode_v1_snapshot_file(1, encode_v1_snapshot_payload(st));
    fixture_put(v1 + "/store/snapshot", std::string(snap.begin(), snap.end()));
    ImportReport rep;
    const Status done = import(v1, to, rep);
    check(done.ok() && count_of(rep, "duty") == 1 && count_of(rep, "own_work") == 0, "the import succeeds: " + done.message);
    if (!done.ok()) return;
    Opened v2(to);
    check(v2.meta().presences.count("alder") == 1, "a presence is under the AI's name as the bus folds it");
    std::uint64_t next = 0;
    std::vector<jobs::OwnedEntry> owned;
    check(nexus::app::engine::A2OwnedStore(*v2.st).load(next, owned).ok() && owned.empty() && next == 8,
          "a released declaration still keeps its id from being given again");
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

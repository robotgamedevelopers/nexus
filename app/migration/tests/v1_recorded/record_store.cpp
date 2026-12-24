// Writes what v1.0.80's own code writes of the made-up v1 of importer_v1_fixture.h (make_v1_whole): store/snapshot,
// store/log, notes/notes and credits, into the directory named, for importer_recorded_test.cpp to hold the fixture to.
// Never built with v2 or run by a test: v1's sources are read here, at v1.0.80, and only their output is kept.
//
// How it was run (in a checkout whose src/ is v1.0.80's; $B a build directory of v2):
//   g++ -std=c++20 -O1 -Isrc app/migration/tests/v1_recorded/record_store.cpp src/store/*.cpp src/sync/bus_envelope.cpp
//       src/sync/ledger.cpp src/sync/notes.cpp $B/app/migration/libnexus_app_migration_v1.a <v2's libraries it needs> -o record
//   ./record app/migration/tests/v1_recorded
//
// The writers: src/store/store.cpp Store::commit and encode_snapshot, src/store/journal.cpp; src/sync/ledger.cpp dutyKey and
// ownKey; src/sync/bus_envelope.cpp busPrompt; src/sync/notes.cpp encodeNotes; src/server/credits_book.h CreditsBook::text.
#include "store/fs.h"
#include "store/store.h"
#include "sync/bus_envelope.h"
#include "sync/ledger.h"
#include "sync/notes.h"
#include "server/credits_book.h"

#include "../importer_v1_fixture.h"

#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <iostream>

// notes.cpp's check of a text as it is posted; nothing is posted here, and its own file needs generated headers.
namespace nexus::sync::codec {
bool tableText(std::string_view) { return true; }
}  // namespace nexus::sync::codec

namespace fx = nexus::app::migration::testing;
namespace mig = nexus::app::migration;
namespace v1 = nexus::store;

namespace {

void must(bool ok, const std::string& what) {
    if (ok) return;
    std::cerr << "record: " << what << "\n";
    std::exit(1);
}

v1::Entry entry_of(const mig::V1Entry& e) {
    v1::Entry o;
    o.kind = e.kind, o.text = e.text, o.closed = e.closed, o.account_email_end = e.account_email_end;
    o.detail_start = e.detail_start, o.bus_prompt = e.bus_prompt, o.answer = e.answer, o.continues = e.continues;
    o.peer = e.peer, o.compaction = e.compaction, o.at_ms = e.at_ms;
    return o;
}

v1::Info info_of(const mig::V1SessionInfo& i) {
    v1::Info o;
    o.ai_name = i.ai_name, o.harness = i.harness, o.account = i.account, o.model = i.model, o.effort = i.effort;
    o.instance = i.instance, o.auto_account = i.auto_account, o.goal = i.goal, o.goal_next_ms = i.goal_next_ms;
    o.closed = i.closed, o.name = i.name, o.harness_name = i.harness_name, o.prompt_name = i.prompt_name;
    o.clean = i.clean, o.archived = i.archived, o.archived_ms = i.archived_ms;
    return o;
}

v1::Driver driver_of(const mig::V1DriverState& d) {
    v1::Driver o;
    o.next_turn = d.next_turn, o.open_turn = d.open_turn, o.session = d.session, o.waiting = d.waiting, o.summary = d.summary;
    o.session_dir = d.session_dir, o.session_account = d.session_account, o.continuation_prompt = d.continuation_prompt;
    o.exhausted_accounts = d.exhausted_accounts, o.model_limit_pending = d.model_limit_pending, o.working = d.working;
    o.waiting_goals = d.waiting_goals, o.goal_turn = d.goal_turn, o.queued_goals = d.queued_goals, o.turn_mail = d.turn_mail;
    o.ended_work = d.ended_work, o.driver_live = d.driver_live, o.ended_work_id = d.ended_work_id;
    o.ended_work_turn = d.ended_work_turn, o.ended_work_repeat = d.ended_work_repeat, o.ended_work_later = d.ended_work_later;
    return o;
}

// The keys of src/sync/ledger.h: v1 reads ours, and writes the same.
std::string ledger_key(const std::string& key) {
    for (const std::string head : {"nexus:duty:", "nexus:own:"}) {
        if (key.compare(0, head.size(), head) != 0) continue;
        const std::string ai = key.substr(head.size(), key.find(':', head.size()) - head.size());
        if (head == "nexus:duty:") {
            const auto got = nexus::sync::dutyFromKey(ai, key);
            must(got.has_value(), "v1 does not read " + key);
            return nexus::sync::dutyKey(ai, got->first, got->second);
        }
        const auto got = nexus::sync::ownFromKey(ai, key);
        must(got.has_value(), "v1 does not read " + key);
        return nexus::sync::ownKey(ai, *got);
    }
    return key;
}

// A bus entry's prompt as v1 frames it: the header's lines, then the sender's words between two lines with a mark.
std::string prompt_of(const mig::V1Entry& e) {
    const std::string native = "nexus/";
    std::string label = e.text.substr(0, e.text.find('\n')), rest = e.text.substr(label.size() + 1);
    const std::string sender = label.compare(0, native.size(), native) == 0 ? label.substr(native.size()) : label;
    const auto gap = rest.find("\n\n");
    std::string head = e.bus_prompt.substr(0, e.bus_prompt.find('\n', e.bus_prompt.find('\n') + 1));
    int drawn = 0;
    return nexus::sync::busPrompt(nexus::sync::BusEnvelope{head, sender, {}, rest.substr(0, gap), rest.substr(gap + 2), {}, {}},
                                  [&]() -> std::uint64_t { return drawn++ % 2 == 0 ? 0x0123456789abcdefull : 0xfedcba9876543210ull; });
}

void put(const std::string& path, const std::string& bytes) { fx::fixture_put(path, bytes); }

std::string slurp(const std::string& path) {
    std::ifstream in(path, std::ios::binary);
    return std::string(std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>());
}

}  // namespace

int main(int argc, char** argv) {
    must(argc == 2, "usage: record <directory>");
    const std::string out = argv[1], work = out + "/work";
    std::filesystem::remove_all(work);
    const mig::V1StoreState want = fx::fixture_store_whole();
    auto fs = v1::make_posix_fs();
    std::unique_ptr<v1::Store> st;
    v1::StoreOptions small;
    small.compact_bytes = 0;  // every step leaves a snapshot
    must(v1::Store::open(*fs, work, small, st).is_ok(), "v1's store opens");
    for (const auto& [id, s] : want.sessions) {
        must(st->next_session() == id, "sessions are made in order");
        std::vector<v1::Change> step(1);
        step[0].kind = v1::Change::Kind::SetInfo;
        step[0].info = info_of(s.info);
        for (const auto& e : s.transcript) {
            if (!e.bus_prompt.empty()) {
                must(prompt_of(e) == e.bus_prompt, "the prompt of a message is v1's:\n" + e.bus_prompt + "\n=== v1:\n" + prompt_of(e));
            }
            v1::Change c;
            c.kind = v1::Change::Kind::Append;
            c.entry = entry_of(e);
            step.push_back(c);
        }
        for (const auto& p : s.queue) {
            v1::Change c;
            c.kind = v1::Change::Kind::Enqueue;
            c.prompt = p;
            step.push_back(c);
        }
        v1::Change d;
        d.kind = v1::Change::Kind::SetDriver;
        d.driver = driver_of(s.driver);
        step.push_back(d);
        const auto done = st->commit(id, step);
        must(done.is_ok(), "v1 commits a session");
    }
    for (const auto& [key, count] : want.raw_applied) {
        for (std::uint64_t n = 1; n <= count; ++n) must(st->commit(0, {}, ledger_key(key), n).is_ok(), "v1 counts " + key);
    }
    st.reset();
    put(out + "/store.snapshot", slurp(work + "/snapshot"));
    must(v1::Store::open(*fs, work, v1::StoreOptions{}, st).is_ok(), "v1's store opens again");
    v1::Change append;
    append.kind = v1::Change::Kind::Append;
    append.entry = entry_of(fx::fixture_entry(1, "The fence is sound.", fx::kT0 + 6000));  // make_v1_data's record
    must(st->commit(2, std::vector<v1::Change>{append}).is_ok(), "v1 appends to its log");
    st.reset();
    put(out + "/store.log", slurp(work + "/log"));
    std::filesystem::remove_all(work);

    const mig::V1NotesState n = fx::fixture_notes();
    nexus::sync::Notes notes;
    notes.next = n.next_id, notes.epoch = n.epoch;
    for (const auto& w : n.wakes) {
        notes.wakes.push_back({w.id, w.author, w.to, w.posted_ms, w.due_ms, w.subject, w.body, w.key, w.session, w.every_ms, w.start_ms});
    }
    for (const auto& b : n.board) {
        nexus::sync::BoardNote note{b.id, b.author, b.to, b.posted_ms, b.text, {}, b.taken_by, b.taken_at_ms};
        for (const auto& f : b.files) note.files.push_back({f.name, f.size});
        notes.board.push_back(note);
    }
    put(out + "/notes", nexus::sync::encodeNotes(notes));

    nexus::server::CreditsBook book;
    must(book.out("acct-north", fx::kFixtureCreditsBackS), "v1's book takes the account");
    put(out + "/credits", book.text());
    return 0;
}

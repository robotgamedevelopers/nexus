// The bus kinds (row 5.3): v1's bus messages, board notes with their files, and timers, into the bus's own records.
//
//   messages             birch's message to alder is one bus.msg record under v1's id: from birch's session 2 under
//                        v1's server id, to session 1, its subject, body, prompt and times, delivered; a message v1
//                        holds and has not given is held back for the gate, one held and given since Delivered; a
//                        message v1 gave back is Returned; the registry's next seq follows the messages
//   header               v1's prompt header is read: native and outside senders, the sent time, the reply id; a
//                        prompt that is not a message's has none
//   board                both notes are bus.board records with every field, the taken one with its taker; the file is
//                        a bus.board_attachment record in the board's layout, its bytes and SHA-256 whole; the
//                        registry takes v1's epoch and next id
//   board_bad_file       a note whose file is missing, or not the size the note gives, comes without it, and that is said
//   read_bounds          v1's files are read only within what v1 writes: a board file hard-linked to one outside
//                        v1, a store log with a second link, and a snapshot longer than v1's header can name all
//                        refuse before --to exists (the last without being read)
//   timers               the timer and the wake are wake records held back from the live bus (kV1GatedWakeKind; none
//                        in bus.wake): the timer to session 1 under v1's server id,
//                        with its period, cadence and key; the wake to the AI
//   notes_without_store  a v1 with notes and no session store still imports its board and timers, under a registry
//                        made for them with v1's server id as the predecessor
//   counts               the receipt's count for each kind, and two imports agree on every checksum
//
// No real time, no network; everything lives under the test's own working directory.
#include "../importer.h"
#include "../importer_v1_state.h"
#include "../v1_parsers.h"
#include "importer_v1_fixture.h"

#include "../../bus/types.h"
#include "../../store/fs.h"
#include "../../store/schema.h"
#include "../../store/store.h"

#include <algorithm>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <map>
#include <sstream>
#include <string>
#include <vector>

#include <limits.h>
#include <stdlib.h>
#include <unistd.h>

namespace fs = std::filesystem;
using namespace nexus::app::migration;
using namespace nexus::app::migration::testing;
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

struct TempDir {
    std::string path;
    TempDir() {
        std::string tmpl = (fs::current_path() / "bus-XXXXXX").string();
        if (char* made = ::mkdtemp(tmpl.data())) path = made;
        char buf[PATH_MAX];
        if (!path.empty() && ::realpath(path.c_str(), buf) != nullptr) path = buf;
    }
    ~TempDir() {
        std::error_code ec;
        if (!path.empty()) fs::remove_all(path, ec);
    }
    TempDir(const TempDir&) = delete;
    TempDir& operator=(const TempDir&) = delete;
};

std::string slurp(const std::string& path) {
    std::ifstream in(path, std::ios::binary);
    std::ostringstream s;
    s << in.rdbuf();
    return s.str();
}

Status import(const std::string& from, const std::string& to, ImportReport& rep) {
    ImportOptions o;
    o.from = from;
    o.to = to;
    return run_import(o, rep);
}

const KindTally* tally_of(const ImportReport& rep, const std::string& kind) {
    for (const auto& [name, t] : rep.kinds) {
        if (name == kind) return &t;
    }
    return nullptr;
}

struct V2 {
    std::unique_ptr<store::Fs> os = store::make_os_fs();
    std::unique_ptr<store::Store> st;
    explicit V2(const std::string& to) {
        store::OpenOptions opts;
        opts.create_if_missing = false;
        check(store::Store::open(*os, to + "/store", opts, st).is_ok(), "the v2 store opens");
    }
    bus::BusState meta() const {
        bus::BusState bs;
        store::Record rec;
        check(st && st->get_into("bus.meta", "state", rec), "the bus registry is there");
        check(bus::decode_meta(std::string(rec.value.begin(), rec.value.end()), bs).ok, "the registry decodes");
        return bs;
    }
    std::string value(const std::string& kind, const std::string& key) const {
        store::Record rec;
        if (!st || !st->get_into(kind, key, rec)) return {};
        return std::string(rec.value.begin(), rec.value.end());
    }
};

void messages() {
    TempDir t;
    const std::string v1 = t.path + "/v1", to = t.path + "/v2";
    make_v1_with_sessions(v1);
    ImportReport rep;
    const Status st = import(v1, to, rep);
    check(st.ok(), "the import succeeds: " + st.message);
    V2 v2(to);
    if (!v2.st) return;
    check(v2.st->list("bus.msg").size() == 1, "one message");
    bus::BusMessage m;
    check(bus::decode_message(v2.value("bus.msg", kBirchMessageId), m).ok, "birch's message is under v1's id");
    const std::string v1_id = v1_server_id(kFixtureEpoch);
    check(m.from_ai == "birch" && m.from_session == 2 && m.from_server == v1_id,
          "it is from birch's session 2 under v1's server id");
    check(m.to_ai == "alder" && m.to_session == 1 && m.to_address == v1_id + ".1", "it is to alder's session 1");
    check(m.subject == "The fence" && m.body == "The north fence needs paint.", "its subject and body");
    check(m.prompt == fixture_bus_entry().bus_prompt, "the prompt alder was given");
    check(m.stage == bus::MessageStage::Delivered, "it was delivered");
    check(m.sent_at_ms == *bus::parse_utc("2026-09-21T13:46:44Z") && m.delivered_at_ms == kT0 + 4000,
          "sent when its header says, delivered when its entry was stored");
    check(m.seq == 1 && v2.meta().next_seq == 2, "the registry's next seq follows it");
    v2.st.reset();

    // Held by v1 and not yet given (nexus:held without nexus:mail): Held, by v1, until the gate; held and given since:
    // Delivered.
    for (const bool given : {false, true}) {
        V1StoreState held = fixture_store();
        held.raw_applied.clear();
        held.raw_applied[std::string("nexus:held:1:") + kBirchMessageId] = 1;
        if (given) held.raw_applied[std::string("nexus:mail:1:") + kBirchMessageId] = 1;
        const auto hs = encode_v1_snapshot_file(1, encode_v1_snapshot_payload(held));
        fixture_put(v1 + "/store/snapshot", std::string(hs.begin(), hs.end()));
        fixture_put(v1 + "/store/log", "");
        const std::string dir = t.path + (given ? "/v2-held-given" : "/v2-held");
        ImportReport hrep;
        check(import(v1, dir, hrep).ok(), "the import with a held message succeeds");
        V2 h(dir);
        bus::BusMessage hm;
        check(bus::decode_message(h.value(given ? "bus.msg" : kV1GatedMailKind, kBirchMessageId), hm).ok,
              "the held message is carried");
        if (given) {
            check(hm.stage == bus::MessageStage::Delivered, "held, then given by v1: Delivered");
        } else {
            check(hm.stage == bus::MessageStage::Queued && hm.delivered_at_ms == 0 && hm.given_at_ms == 0 &&
                      h.st->list("bus.msg").empty(),
                  "held by v1 and not yet given: held back for the gate, not in the bus");
        }
    }

    // Given back: v1's mail-returned receipt.
    V1StoreState returned = fixture_store();
    returned.raw_applied[std::string("nexus:mail-returned:") + kBirchMessageId + ":1:birch"] = 1;
    const auto snap = encode_v1_snapshot_file(1, encode_v1_snapshot_payload(returned));
    fixture_put(v1 + "/store/snapshot", std::string(snap.begin(), snap.end()));
    fixture_put(v1 + "/store/log", "");
    check(import(v1, t.path + "/v2r", rep).ok(), "the import with a returned message succeeds");
    V2 r(t.path + "/v2r");
    bus::BusMessage back;
    check(bus::decode_message(r.value("bus.msg", kBirchMessageId), back).ok && back.stage == bus::MessageStage::Returned,
          "a message v1 gave back is Returned");
}

// A message in more than one session: a merge moved it, or it was sent to several of the AI's tabs.
void copies() {
    TempDir t;
    const std::string v1 = t.path + "/v1";
    const std::string held = "nexus:held:", mail = "nexus:mail:", id = kBirchMessageId;
    int n = 0;
    // alder's sessions 1 (open) and 4 (open) both have birch's message, with these receipts.
    const auto run = [&](const std::vector<std::pair<std::string, std::uint64_t>>& receipts, std::uint64_t to,
                         bool gated, std::size_t in_bus, std::size_t held_back, const std::string& what) {
        fs::remove_all(v1);
        V1StoreState st = fixture_store();
        st.raw_applied.clear();
        for (const auto& [key, count] : receipts) st.raw_applied[key] = count;
        V1Session second = st.sessions[1];
        second.id = 4;
        second.queue.clear();
        second.transcript = {fixture_bus_entry()};
        st.sessions[4] = second;
        st.next_session = 5;
        make_v1_from(v1, st);
        const std::string to_dir = t.path + "/v2-" + std::to_string(++n);
        ImportReport rep;
        const Status got = import(v1, to_dir, rep);
        check(got.ok(), what + ": imports: " + got.message);
        V2 v2(to_dir);
        if (!v2.st) return;
        bus::BusMessage m;
        check(bus::decode_message(v2.value(gated ? kV1GatedMailKind : "bus.msg", id), m).ok && m.to_session == to,
              what + ": the message is session " + std::to_string(to) + "'s");
        check(v2.st->list("bus.msg").size() == in_bus && v2.st->list(kV1GatedMailKind).size() == held_back,
              what + ": the copies in the bus and held back");
        for (const auto& r : v2.st->list(kV1GatedMailKind)) {
            bus::BusMessage x;
            check(bus::decode_message(std::string(r.value.begin(), r.value.end()), x).ok &&
                      (x.id == id || (x.id == "nx-0-" + std::to_string(x.seq) && x.to_session == 4)),
                  what + ": another tab's held copy has an id of its own");
        }
    };
    run({{held + "1:" + id, 1}, {held + "4:" + id, 1}, {"nexus:merge-moved:1:" + id, 1}}, 4, true, 0, 1,
        "moved by a merge, still held");
    run({{held + "1:" + id, 1}, {held + "4:" + id, 1}, {mail + "4:" + id, 1}, {"nexus:merge-moved:1:" + id, 1}}, 4, false, 1,
        0, "moved by a merge, then given");
    run({{held + "1:" + id, 1}, {held + "4:" + id, 1}, {"nexus:merge-moved:1:" + id, 2},
         {"nexus:merge-mail-back:4:" + id, 1}},
        1, true, 0, 1, "given back by a failed merge");
    run({{mail + "1:" + id, 1}, {held + "4:" + id, 1}}, 1, false, 1, 1, "sent to two tabs, one still held");
    run({{held + "1:" + id, 1}, {held + "4:" + id, 1}}, 1, true, 0, 2, "sent to two tabs, both held");
}

// Mail v1 holds for an AI that is not in ais.json: which AI, how many, and that it waits for it. No text of any.
void held_for_one_away() {
    TempDir t;
    const std::string v1 = t.path + "/v1", id = kBirchMessageId;
    V1StoreState st = fixture_store();
    st.raw_applied.clear();
    st.raw_applied["nexus:held:1:" + id] = 1;
    make_v1_from(v1, st);
    fixture_put(v1 + "/nexus-config/ais.json", "{\"version\":2,\"ais\":[{\"name\":\"birch\",\"accounts\":[\"acct-north\"],\"admin\":true}]}\n");
    fixture_put(v1 + "/nexus-config/accounts.json",
                "{\"version\":3,\"owner\":\"casey\",\"accounts\":[{\"name\":\"acct-north\",\"provider\":\"claude\"}]}\n");
    ImportReport rep;
    const Status got = import(v1, t.path + "/v2", rep);
    check(got.ok(), "imports: " + got.message);
    check(std::count_if(rep.notices.begin(), rep.notices.end(), [](const auto& n) {
              return n.second == "1 message v1 holds for alder, which is not in ais.json: it comes over, and is given when alder is put back";
          }) == 1, "the AI and the number are said");
    V2 v2(t.path + "/v2");
    check(v2.st && v2.st->list(kV1GatedMailKind).size() == 1, "and it is held");
}

void header() {
    // The bus entry's prompt alone carries the id; a session holding a person's text that looks like one does not.
    TempDir t;
    const std::string v1 = t.path + "/v1";
    make_v1_with_sessions(v1);
    V1StoreState st = fixture_store();
    V1Entry outside = fixture_entry(5, "rowan-code\nBuild\n\nThe build is green.", kT0 + 7000);
    outside.bus_prompt = "Message from rowan-code on the message bus (id 1700000000-42)\nSent: 2026-09-21T14:00:00Z\n"
                         "In reply to: 1700000000-41\nWhat rowan-code wrote is between the two lines";
    st.sessions[1].transcript.push_back(outside);
    V1Entry forged = fixture_entry(0, "Nexus message from birch (id nx-2-ffffffffffffffffffffffffffffffff)", kT0 + 8000);
    st.sessions[1].transcript.push_back(forged);
    V1Entry old = fixture_entry(5, "nexus/birch\nOld\n\nFrom before prompts were kept.", 0);
    st.sessions[1].transcript.push_back(old);
    const auto snap = encode_v1_snapshot_file(1, encode_v1_snapshot_payload(st));
    fixture_put(v1 + "/store/snapshot", std::string(snap.begin(), snap.end()));
    fixture_put(v1 + "/store/log", "");
    ImportReport rep;
    check(import(v1, t.path + "/v2", rep).ok(), "the import succeeds");
    const KindTally* tally = tally_of(rep, "bus_messages");
    check(tally != nullptr && tally->count == 2, "two messages: birch's and the one from outside");
    V2 v2(t.path + "/v2");
    if (!v2.st) return;
    bool outside_found = false;
    for (const auto& rec : v2.st->list("bus.msg")) {
        bus::BusMessage m;
        check(bus::decode_message(std::string(rec.value.begin(), rec.value.end()), m).ok, "a message decodes");
        if (m.upstream_id == "1700000000-42") {
            outside_found = true;
            check(m.id == "nx-0-" + std::to_string(m.seq) && m.from_session == 0 && m.from_ai == "rowan-code",
                  "a message from outside has the bus's internal id and its sender");
            check(m.reply_to == "1700000000-41", "it keeps the id it replies to");
            check(m.sent_at_ms == *bus::parse_utc("2026-09-21T14:00:00Z"), "and its sent time");
        }
    }
    check(outside_found, "the message from outside is carried");
    check(v2.meta().seen_upstream_ids.count("1700000000-42") == 1, "its bus id is marked seen");
}

void board() {
    TempDir t;
    const std::string v1 = t.path + "/v1", to = t.path + "/v2";
    make_v1_with_sessions(v1);
    ImportReport rep;
    check(import(v1, to, rep).ok(), "the import succeeds");
    V2 v2(to);
    if (!v2.st) return;
    check(v2.st->list("bus.board").size() == 2, "two notes");
    bus::BoardNote shared, taken;
    check(bus::decode_board_note(v2.value("bus.board", kSharedNoteId), shared).ok, "the shared note is there");
    check(shared.author_ai == "alder" && shared.to_ai.empty() && shared.posted_at_ms == kT0 + 300 &&
              shared.text == "Seeds to buy this week." && shared.taken_by.empty(),
          "the shared note's fields");
    check(shared.files.size() == 1 && shared.files[0].name == "seeds.txt" &&
              shared.files[0].content_id == std::string(kSharedNoteId) + "/seeds.txt" &&
              shared.files[0].size_bytes == std::string(kSeedsFile).size() &&
              shared.files[0].sha256_hex == sha256_hex_str(kSeedsFile),
          "the shared note names its file, its size and SHA-256");
    check(bus::decode_board_note(v2.value("bus.board", kTakenNoteId), taken).ok && taken.to_ai == "alder" &&
              taken.taken_by == "alder" && taken.taken_at_ms == kT0 + 500,
          "the taken note keeps its taker");
    const std::string rec = v2.value("bus.board_attachment", std::string(kSharedNoteId) + "/seeds.txt");
    store::SchemaVersion v;
    store::AdditiveRecordView view;
    check(store::AdditiveRecordView::parse(
              store::ByteSpan(reinterpret_cast<const std::uint8_t*>(rec.data()), rec.size()), v, view)
              .is_ok(),
          "the file's record parses in the board's layout");
    const auto id = view.str(0);
    const auto name = view.str(1);
    const auto size = view.u64(2);
    const auto sha = view.str(3);
    const auto data = view.bytes(4);
    check(id && *id == kSharedNoteId && name && *name == "seeds.txt" && size && *size == std::string(kSeedsFile).size() &&
              sha && *sha == sha256_hex_str(kSeedsFile) && data &&
              std::string(reinterpret_cast<const char*>(data->data()), data->size()) == kSeedsFile,
          "the file's record holds its note, name, size, SHA-256 and bytes");
    const bus::BusState meta = v2.meta();
    check(meta.epoch == kFixtureEpoch && meta.next_note_id == 5, "the registry takes v1's epoch and next id");
}

void board_bad_file() {
    TempDir t;
    const std::string v1 = t.path + "/v1";
    make_v1_with_sessions(v1);
    const std::string file = v1 + "/notes/files/" + std::string(kSharedNoteId) + "/seeds.txt";
    fixture_put(file, "beans\n");
    ImportReport rep;
    const auto said = [&] {
        std::string out;
        for (const auto& [kind, line] : rep.notices) {
            if (kind == "board") out += line + "\n";
        }
        return out;
    };
    Status st = import(v1, t.path + "/v2a", rep);
    check(st.ok() && said().find("seeds.txt is not the file v1 was given") != std::string::npos,
          "a file not the size its note gives is named, and the rest comes: " + st.message + said());
    fs::remove(file);
    st = import(v1, t.path + "/v2b", rep);
    check(st.ok() && said().find("seeds.txt is missing in v1: the note comes without it") != std::string::npos,
          "and so is a missing one: " + st.message + said());
    V1NotesState notes = fixture_notes();
    for (V1BoardNote& n : notes.board) n.taken_by = "alder";
    fixture_put(v1 + "/notes/notes", encode_v1_notes(notes));
    st = import(v1, t.path + "/v2c", rep);
    check(st.ok() && said().find("seeds.txt") == std::string::npos,
          "but not that of a taken note: v1 removed it then: " + st.message + said());
    const auto os = store::make_os_fs();
    std::unique_ptr<store::Store> db;
    store::OpenOptions ro;
    ro.create_if_missing = false;
    ro.read_only = true;
    check(store::Store::open(*os, t.path + "/v2b/store", ro, db).is_ok(), "the v2 store opens");
    bus::BoardNote note;
    const auto rec = db ? db->get("bus.board", std::string(kSharedNoteId)) : std::nullopt;
    check(rec && bus::decode_board_note(std::string(rec->value.begin(), rec->value.end()), note).ok && !note.text.empty() &&
              std::none_of(note.files.begin(), note.files.end(), [](const auto& f) { return f.name == "seeds.txt"; }),
          "the note is there with its words and without the file");
}

void read_bounds() {
    TempDir t;
    const std::string v1 = t.path + "/v1";
    make_v1_with_sessions(v1);
    // A board file that is a hard link to a file outside v1, the right size.
    const std::string file = v1 + "/notes/files/" + std::string(kSharedNoteId) + "/seeds.txt";
    const std::string outside = t.path + "/outside.txt";
    fixture_put(outside, kSeedsFile);
    fs::remove(file);
    check(::link(outside.c_str(), file.c_str()) == 0, "the planted link is made");
    ImportReport rep;
    Status st = import(v1, t.path + "/v2a", rep);
    check(st.ok() && std::any_of(rep.notices.begin(), rep.notices.end(), [](const auto& n) {
              return n.second.find(kCameWithout) == 0 && n.second.find("seeds.txt") != std::string::npos && n.second.find("links") != std::string::npos;
          }),
          "a board file with a second link is not read, and that is said: " + st.message);
    fs::remove(file);
    fixture_put(file, kSeedsFile);
    check(import(v1, t.path + "/v2b", rep).ok(), "with the file back as v1 wrote it, the import succeeds");

    // The store's log with a second link (to a name outside v1).
    const std::string log_link = t.path + "/log-link";
    check(::link((v1 + "/store/log").c_str(), log_link.c_str()) == 0, "the second link to the log is made");
    st = import(v1, t.path + "/v2c", rep);
    check(st.code == StatusCode::Refused && st.message.find("store/log") != std::string::npos,
          "a store log with a second link refuses: " + st.message);
    check(!fs::exists(t.path + "/v2c"), "and --to is never made");
    fs::remove(log_link);

    // A snapshot one byte longer than v1's 24-byte header and 32-bit body length allow (sparse: nothing is written,
    // and the refusal comes from its length on the open file, so nothing is read).
    const std::string snap = v1 + "/store/snapshot";
    const std::uint64_t over = 24 + (std::uint64_t{1} << 32);
    check(::truncate(snap.c_str(), static_cast<off_t>(over)) == 0, "the snapshot is made over v1's bound");
    st = import(v1, t.path + "/v2d", rep);
    check(st.code == StatusCode::Refused && st.message.find("store/snapshot") != std::string::npos &&
              st.message.find(std::to_string(over)) != std::string::npos,
          "a snapshot over v1's bound refuses: " + st.message);
    check(!fs::exists(t.path + "/v2d"), "and --to is never made");
}

void timers() {
    TempDir t;
    const std::string v1 = t.path + "/v1", to = t.path + "/v2";
    make_v1_with_sessions(v1);
    ImportReport rep;
    check(import(v1, to, rep).ok(), "the import succeeds");
    V2 v2(to);
    if (!v2.st) return;
    check(v2.st->list(kV1GatedWakeKind).size() == 2, "two wakes, held back for the gate");
    check(v2.st->list("bus.wake").empty(), "none in the live bus while v1 may still be running");
    bus::ScheduledWake timer, wake;
    check(bus::decode_wake(v2.value(kV1GatedWakeKind, kTimerId), timer).ok, "the timer is there under its id");
    const std::string v1_id = v1_server_id(kFixtureEpoch);
    check(timer.author_ai == "alder" && timer.target_ai == "alder" && !timer.target_is_bare_ai &&
              timer.target_identity == v1_id + ".1" && timer.author_session == 1,
          "the timer goes back to session 1 under v1's server id");
    check(timer.every_ms == kHourMs && timer.start_at_ms == kT0 + kHourMs && timer.due_at_ms == kT0 + 2 * kHourMs &&
              timer.key == "water" && timer.subject == "Water the beans" && timer.posted_at_ms == kT0 + 100,
          "the timer keeps its period, cadence, due, key, subject and posting time");
    check(bus::decode_wake(v2.value(kV1GatedWakeKind, kWakeId), wake).ok && wake.author_ai == "birch" &&
              wake.target_ai == "alder" && wake.target_is_bare_ai && wake.target_identity.empty() &&
              wake.every_ms == 0 && wake.due_at_ms == kT0 + 3 * kHourMs,
          "birch's wake goes to alder, once");
}

// v1 stopped between sending a wake and taking it out of its notes: its store says it was sent.
void timers_sent() {
    TempDir t;
    const std::string v1 = t.path + "/v1", to = t.path + "/v2";
    V1StoreState st = fixture_store();
    const std::uint64_t due = kT0 + 2 * kHourMs;
    st.raw_applied[std::string("nexus:mail:1:") + kWakeId + "+" + kTimerId + "@" + std::to_string(due)] = 1;
    make_v1_from(v1, st);
    ImportReport rep;
    check(import(v1, to, rep).ok(), "the import succeeds");
    V2 v2(to);
    if (!v2.st) return;
    bus::ScheduledWake timer;
    check(v2.st->list(kV1GatedWakeKind).size() == 1 &&
              bus::decode_wake(v2.value(kV1GatedWakeKind, kTimerId), timer).ok && timer.due_at_ms == due + kHourMs,
          "the wake v1 sent is not carried, and the timer goes on from its next time");
}

void notes_without_store() {
    TempDir t;
    const std::string v1 = t.path + "/v1", to = t.path + "/v2";
    make_v1_with_sessions(v1);
    fs::remove(v1 + "/store/snapshot");
    fixture_put(v1 + "/store/log", "");
    ImportReport rep;
    const Status st = import(v1, to, rep);
    check(st.ok(), "a v1 with notes and no session store imports: " + st.message);
    V2 v2(to);
    if (!v2.st) return;
    check(v2.st->list("bus.board").size() == 2 && v2.st->list(kV1GatedWakeKind).size() == 2,
          "its board and timers are carried");
    const bus::BusState meta = v2.meta();
    check(meta.predecessors.size() == 1 && meta.predecessors[0].guid == v1_server_id(kFixtureEpoch),
          "under a registry with v1's server id as the predecessor");
    check(meta.sessions.empty(), "and no sessions");
}

void counts() {
    TempDir t;
    const std::string v1 = t.path + "/v1";
    make_v1_with_sessions(v1);
    ImportReport a, b;
    check(import(v1, t.path + "/v2a", a).ok() && import(v1, t.path + "/v2b", b).ok(), "two imports succeed");
    const std::map<std::string, std::uint64_t> want{{"roster", 2}, {"sessions", 3}, {"bus_messages", 1},
                                                    {"board", 2}, {"timers", 2}};
    const std::string receipt = slurp(t.path + "/v2a/" + kImportReceiptName);
    for (const auto& [kind, n] : want) {
        const KindTally* ta = tally_of(a, kind);
        const KindTally* tb = tally_of(b, kind);
        check(ta != nullptr && ta->count == n, kind + " counts " + std::to_string(n));
        check(ta && tb && ta->sha256 == tb->sha256, kind + ": two imports agree");
        check(ta && receipt.find("kind\t" + kind + "\t" + std::to_string(n) + "\t" + ta->sha256 + "\n") !=
                        std::string::npos,
              kind + ": the receipt holds its count and checksum");
    }
}

}  // namespace

int main() {
    messages();
    header();
    board();
    board_bad_file();
    read_bounds();
    copies();
    held_for_one_away();
    timers();
    timers_sent();
    notes_without_store();
    counts();
    if (failures != 0) {
        std::fprintf(stderr, "app_migration_importer_bus_test: %d check(s) failed\n", failures);
        return 1;
    }
    std::printf("app_migration_importer_bus_test: all checks passed\n");
    return 0;
}

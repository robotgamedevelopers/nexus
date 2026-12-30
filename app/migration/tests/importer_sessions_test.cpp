// The sessions kind (row 5.3): v1's sessions and transcripts, with their times, into the records the v2 engine reads.
//
//   entry_time_codec         v1.0.80's entry time (at_ms) is read for every kind that has a tail, written after the
//                            fields before it, and an entry without one encodes as before (v1_parsers.cpp)
//   sessions_end_to_end      a made-up v1 (snapshot and log) imports: one driver session record per v1 session, each
//                            transcript whole with its kinds, turns and times; what v1 still owes (the person's queue,
//                            the open turn, prompts waiting for the driver) held back for the gate, never in the v2
//                            driver's queue; the bus registry holds the
//                            sessions with v1's ids, the archived one archived, each AI's continuing session, v1's next
//                            id, and v1's server id (made from its notes epoch) as the predecessor; the receipt holds
//                            the count and a checksum two imports agree on
//   server_id                v1's server id is a GUID, the same for the same epoch, different for another; a minted
//                            one is a random version 4 GUID
//   no_epoch_mints           a v1 with sessions and no notes file (no epoch) gets a minted id, different on each
//                            import, recorded as a notice in the report and the receipt
//   no_store                 a v1 with no session store: count 0 and no v2 store made
//   log_and_snapshot         a log damaged before whole records, or older than the snapshot, refuses; a torn end comes, and is said
//   bad_store_refuses        a torn snapshot refuses before --to; a session whose harness v2 has no driver for is archived
//                            exists
//   stopped_stays_stopped    an AI the person stopped in v1 is stopped in v2, on the bus and in its session, also after
//                            the gate gave the session what v1 owed it; one prompted since is not
//   too_long_is_no_length    a session over 64 MiB arrives whole, kept as v2's own server keeps one
//   too_long_an_entry_refuses  an entry no record can hold refuses by session and size, before --to exists;
//                            so do prompts v1 never sent
//   cleared_stays_cleared    nothing from before a /clear is shown, held or counted as a reply
//
// No real time, no network; everything lives under the test's own working directory.
#include "../importer.h"
#include "../importer_gate.h"
#include "../importer_v1_state.h"
#include "../v1_parsers.h"
#include "importer_v1_fixture.h"

#include "../../bus/muted.h"
#include "../../bus/types.h"
#include "../../drivers/fresh_summary.h"
#include "../../drivers/session_record.h"
#include "../../drivers/sessions.h"
#include "../../sync/prompt_outbox.h"
#include "../../store/fs.h"
#include "../../store/schema.h"
#include "../../store/store.h"

#include <algorithm>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <functional>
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
namespace drivers = nexus::app::drivers;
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
        std::string tmpl = (fs::current_path() / "sessions-XXXXXX").string();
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
    o.home_dir = from + "-home";
    fs::create_directories(o.home_dir);
    o.to = to;
    return run_import(o, rep);
}

const KindTally* tally_of(const ImportReport& rep, const std::string& kind) {
    for (const auto& [name, t] : rep.kinds) {
        if (name == kind) return &t;
    }
    return nullptr;
}

// v1 writes an AI's default instance into each of its sessions (src/sync/hub.cpp:3468-3470), so a tab that names it is
// on this server as one that names none; one that names an instance ais.json no longer has is the default's too
// (hub.cpp:3486-3488). A tab on another of the AI's instances keeps that instance's directory, and is never the main one.
void instances() {
    TempDir d;
    const std::string v1 = d.path + "/v1", to = d.path + "/v2";
    V1StoreState st = fixture_store();
    V1Session first = st.sessions[1];
    first.driver = V1DriverState{};
    first.queue.clear();
    std::uint64_t id = st.next_session;
    const std::vector<std::string> names = {"barn", "main", "gone", ""};
    std::vector<std::uint64_t> ids;
    st.sessions[1].info.closed = true;
    for (const std::string& name : names) {
        first.id = id;
        first.info.instance = name;
        st.sessions[id] = first;
        ids.push_back(id++);
    }
    st.next_session = id;
    make_v1_from(v1, st);
    std::string ais = slurp(v1 + "/nexus-config/ais.json");
    const std::string alder = "\"name\":\"alder\"";
    check(ais.find(alder) != std::string::npos, "the fixture names alder");
    ais.replace(ais.find(alder), alder.size(),
                alder + R"(,"instances":[{"name":"main","machine":"here","dir":"/made/up/alder"},)"
                        R"({"name":"barn","machine":"here","dir":"/made/up/barn"}])");
    fixture_put(v1 + "/nexus-config/ais.json", ais);
    ImportReport rep;
    const Status imported = import(v1, to, rep);
    check(imported.ok(), "a v1 whose AI has instances imports: " + imported.message);
    if (!imported.ok()) return;

    auto os = store::make_os_fs();
    std::unique_ptr<store::Store> v2;
    store::OpenOptions opts;
    opts.create_if_missing = false;
    check(store::Store::open(*os, to + "/store", opts, v2).is_ok(), "v2's store opens");
    if (!v2) return;
    const auto meta = v2->get("bus.meta", "state");
    bus::BusState bs;
    check(meta && bus::decode_meta(std::string(meta->value.begin(), meta->value.end()), bs).ok, "the registry reads");
    std::uint64_t uid = 0;
    for (const auto& s : bs.sessions) {
        for (const std::uint64_t want : ids) {
            if (s.id != want) continue;
            uid = s.ai_uid;
            check(s.instance == "local", "session " + std::to_string(want) + " is on this server, not on " + s.instance);
        }
    }
    check(uid != 0 && bs.continuing_sessions.count(uid) == 1 && bs.continuing_sessions[uid] == ids[1],
          "the main session is the lowest open one on the default instance");
    const auto barn = v2->get(std::string(drivers::DriverSessionManager::kSessionKind), std::to_string(ids[0]));
    check(barn && std::string(barn->value.begin(), barn->value.end()).find("\"instance\":\"barn\"") != std::string::npos,
          "the barn's tab is still the barn's");
}

void entry_time_codec() {
    V1StoreState st;
    st.next_session = 2;
    V1Session& s = st.sessions[1];
    s.id = 1;
    s.info.ai_name = "alder";
    s.info.harness = "claude";
    for (std::uint8_t kind : {0, 1, 2, 3, 5}) {
        V1Entry e = fixture_entry(kind, "text " + std::to_string(kind), kT0 + kind);
        if (kind == 5) e.bus_prompt = "Nexus message from birch (id nx-2-1)";
        s.transcript.push_back(e);
        s.transcript.push_back(fixture_entry(kind, "untimed " + std::to_string(kind), 0));
    }
    V1Entry peer = fixture_entry(1, "peer", kT0 + 9);
    peer.peer = true;
    peer.continues = true;
    s.transcript.push_back(peer);
    V1Entry notice = fixture_entry(2, "notice", kT0 + 10);
    notice.detail_start = 3;
    notice.compaction = true;
    s.transcript.push_back(notice);
    const auto snap = encode_v1_snapshot_file(1, encode_v1_snapshot_payload(st));
    V1StoreState back;
    check(parse_v1_store_bytes(snap, true, {}, false, back).ok(), "a snapshot with timed entries reads back");
    check(back.sessions.count(1) == 1 && back.sessions[1].transcript == s.transcript,
          "every entry reads back with its time and every field before it");

    // An entry with no time is the frame v1 wrote before it kept times: the text and nothing after it.
    V1StoreState plain;
    plain.next_session = 2;
    plain.sessions[1] = s;
    plain.sessions[1].transcript = {fixture_entry(0, "x", 0)};
    const auto bytes = encode_v1_snapshot_payload(plain);
    const std::string frame = std::string("\x00\x01\x01\x00\x00\x00x", 7);
    check(std::string(bytes.begin(), bytes.end()).find(std::string("\x07\x00\x00\x00", 4) + frame) != std::string::npos,
          "an untimed person's entry is the 7-byte frame of before");
}

void sessions_end_to_end() {
    TempDir t;
    const std::string v1 = t.path + "/v1", to = t.path + "/v2";
    make_v1_with_sessions(v1);
    ImportReport rep;
    const Status st = import(v1, to, rep);
    check(st.ok(), "a v1 with sessions imports: " + st.message);
    const KindTally* tally = tally_of(rep, "sessions");
    check(tally != nullptr && tally->count == 3, "the report counts three sessions");

    auto os = store::make_os_fs();
    std::unique_ptr<store::Store> s2;
    store::OpenOptions opts;
    opts.create_if_missing = false;
    check(store::Store::open(*os, to + "/store", opts, s2).is_ok(), "the v2 store opens");
    if (!s2) return;
    const auto records = s2->list(std::string(drivers::DriverSessionManager::kSessionKind));
    check(records.size() == 3, "one driver session record per v1 session");
    std::map<std::string, drivers::SessionSnapshot> snaps;
    for (const auto& r : records) {
        drivers::SessionSnapshot snap;
        bool move_over = false;
        check(drivers::SessionRecords(*s2).load(r, snap, move_over).is_ok(),
              "the record " + r.key + " decodes with the manager's own reader");
        check(snap.global_id.size() > 37 && snap.global_id.substr(37) == snap.config.session_id, "the record names v2's server, as v2 itself stamps one");
        snaps[r.key] = snap;
    }
    using K = drivers::SessionSnapshot::TranscriptItem::Kind;
    const auto& a = snaps["1"];
    check(a.config.ai_name == "alder" && a.config.account == "acct-north" && a.config.model == "model-a" &&
              a.config.effort == "medium" && a.config.harness == drivers::Harness::Claude,
          "alder's session keeps its AI, account, model, effort and harness");
    check(a.account_pinned, "a session v1 had on the account the person named stays on it at a limit");
    check(a.transcript.size() == 6, "alder's transcript has its six entries");
    if (a.transcript.size() == 6) {
        const K kinds[] = {K::UserPrompt, K::AiText, K::Tool, K::Notice, K::Bus, K::AiText};
        const std::uint64_t turns[] = {1, 1, 1, 1, 2, 2};
        const std::uint64_t times[] = {1000, 2000, 2500, 3000, 4000, 5000};
        for (std::size_t i = 0; i < 6; ++i) {
            check(a.transcript[i].kind == kinds[i], "entry " + std::to_string(i) + "'s kind maps");
            check(a.transcript[i].turn == turns[i], "entry " + std::to_string(i) + " is in its turn");
            check(a.transcript[i].at_ms == kT0 + times[i], "entry " + std::to_string(i) + " keeps its time");
        }
        check(a.transcript[4].peer && a.transcript[4].text == fixture_bus_entry().text,
              "birch's message is another AI's, as v1 showed it");
        check(!a.transcript[0].peer && a.transcript[0].text == "Plan the garden.", "the person's prompt is carried");
    }
    check(a.next_turn == 3, "the next turn follows the last one");
    check(a.queue.empty(), "the person's queued prompt is not in the v2 driver's queue (v1 runs it while it runs)");
    // What v1 still owes, held back for the gate (importer.h kV1PendingKind): alder's queued prompt; birch's open turn
    // and the prompt waiting for its driver.
    const auto owed = [&](const std::string& sid, std::uint64_t& open_turn, std::string& cont,
                          std::vector<std::string>& waiting, std::vector<std::string>& queued) {
        store::Record r;
        if (!s2->get_into(kV1PendingKind, sid, r)) return false;
        store::SchemaVersion v;
        store::AdditiveRecordView view;
        if (!store::AdditiveRecordView::parse(store::ByteSpan(r.value.data(), r.value.size()), v, view).is_ok()) {
            return false;
        }
        std::size_t i = 0;
        open_turn = view.u64(i++).value_or(~0ull);
        cont = std::string(view.str(i++).value_or("?"));
        const std::uint64_t n = view.u64(i++).value_or(0);
        for (std::uint64_t k = 0; k < n; ++k) waiting.emplace_back(view.str(i++).value_or("?"));
        const std::uint64_t m = view.u64(i++).value_or(0);
        for (std::uint64_t k = 0; k < m; ++k) queued.emplace_back(view.str(i++).value_or("?"));
        return true;
    };
    {
        std::uint64_t ot = 0;
        std::string cont;
        std::vector<std::string> waiting, queued;
        check(owed("1", ot, cont, waiting, queued) && ot == 0 && waiting.empty() &&
                  queued == std::vector<std::string>{"And the gate?"},
              "alder's queued prompt is held back for the gate");
        waiting.clear();
        queued.clear();
        check(owed("2", ot, cont, waiting, queued) && ot == 2 && cont == "Carry on with the fence." &&
                  waiting == std::vector<std::string>{"And the shed roof."} && queued.empty(),
              "birch's open turn and waiting prompt are held back for the gate");
        store::Record none;
        check(!s2->get_into(kV1PendingKind, "3", none), "a session that owes nothing has no record");
    }
    const auto& b = snaps["2"];
    check(!b.account_pinned, "one that changed accounts by itself does so here");
    check(b.transcript.size() == 2 && b.transcript[1].text == "The fence is sound." &&
              b.transcript[1].at_ms == kT0 + 6000,
          "the entry v1's log appended after its snapshot is carried, with its time");
    const auto& c = snaps["3"];
    check(c.config.harness == drivers::Harness::Codex, "the archived session keeps its own harness");
    check(c.transcript.size() == 2 && c.transcript[1].at_ms == 0, "an entry v1 kept no time for has none");

    // The record survives the manager writing it again: the time is part of the record (sessions.cpp).
    drivers::SessionSnapshot again;
    check(drivers::decode_session_record(store::ByteSpan(drivers::encode_session_record(a)), again).is_ok() &&
              again.transcript.size() == a.transcript.size() && again.transcript[3].at_ms == kT0 + 3000,
          "a time survives the manager's own write and read");

    store::Record meta;
    check(s2->get_into("bus.meta", "state", meta), "the bus registry is written");
    bus::BusState bs;
    check(bus::decode_meta(std::string(meta.value.begin(), meta.value.end()), bs).ok, "the registry decodes");
    check(bs.server_guid.size() == 36, "v2's server has its id: " + bs.server_guid);
    for (const auto& r : s2->list(std::string(drivers::DriverSessionManager::kSessionKind))) {
        drivers::SessionSnapshot snap;
        check(drivers::decode_session_record(store::ByteSpan(r.value), snap).is_ok() &&
                  snap.global_id == bs.server_guid + "." + r.key,
              "and session " + r.key + " names it: " + snap.global_id);
    }
    check(bs.next_session_id == 4, "the next session id is v1's");
    check(bs.predecessors.size() == 1 && bs.predecessors[0].guid == v1_server_id(kFixtureEpoch) &&
              bs.predecessors[0].next_session == 4,
          "v1's server id is the predecessor, below v1's next id");
    check(bs.sessions.size() == 3, "three bus sessions");
    std::map<std::uint64_t, bus::SessionEndpoint> by_id;
    for (const auto& sess : bs.sessions) by_id[sess.id] = sess;
    check(by_id[1].ai_name == "alder" && !by_id[1].archived && by_id[1].has_replied && by_id[1].instance == "local",
          "alder's session 1 is open on the default instance and has replied");
    check(by_id[3].archived && by_id[3].slug == "old-work", "session 3 is archived with its name");
    {
        store::Record named;
        check(s2->get_into(nexus::app::sync::kKindSessionName, "3", named) &&
                  std::string(named.value.begin(), named.value.end()) == "old-work",
              "the person's name is kept as session_name");
        store::Record none;
        check(!s2->get_into(nexus::app::sync::kKindSessionName, "1", none) &&
                  !s2->get_into(nexus::app::sync::kKindSessionName, "2", none),
              "a session the person did not name has no session_name");
    }
    std::uint64_t alder_uid = 0, birch_uid = 0;
    for (const auto& ai : bs.ais) {
        if (ai.name == "alder") alder_uid = ai.ai_uid;
        if (ai.name == "birch") birch_uid = ai.ai_uid;
        check(!ai.removed, ai.name + " is in the roster, not removed");
    }
    check(bs.continuing_sessions[alder_uid] == 1 && bs.continuing_sessions[birch_uid] == 2,
          "each AI's continuing session is its open one");
    s2.reset();

    const std::string receipt = slurp(to + "/" + kImportReceiptName);
    check(tally != nullptr && receipt.find("kind\tsessions\t3\t" + tally->sha256 + "\n") != std::string::npos,
          "the receipt holds the sessions' count and checksum");
    ImportReport rep2;
    check(import(v1, t.path + "/v2-again", rep2).ok(), "a second import into a new directory succeeds");
    const KindTally* tally2 = tally_of(rep2, "sessions");
    check(tally && tally2 && tally->sha256 == tally2->sha256, "two imports of the same v1 agree");
}

// Each kind of entry v1 writes, with each mark, is that in v2: as v2's own server writes one (DriverSessionManager: open_turn's and
// steer_open_turn's Bus entries, the tool's line, the notices).
void every_kind_of_entry() {
    TempDir t;
    const std::string v1 = t.path + "/v1", to = t.path + "/v2";
    V1StoreState st1 = fixture_store_whole();
    add_every_entry(st1, 4);
    make_v1_whole(v1, st1);
    ImportReport rep;
    const Status st = import(v1, to, rep);
    check(st.ok(), "it imports: " + st.message);
    auto os = store::make_os_fs();
    std::unique_ptr<store::Store> s2;
    store::OpenOptions opts;
    opts.create_if_missing = false;
    check(store::Store::open(*os, to + "/store", opts, s2).is_ok(), "the v2 store opens");
    if (!s2) return;
    const auto snap = drivers::whole_session_record(*s2, "4");
    drivers::SessionSnapshot s;
    check(snap && drivers::decode_session_record(store::ByteSpan(snap->value), s).is_ok(), "the session decodes");
    using Item = drivers::SessionSnapshot::TranscriptItem;
    using K = Item::Kind;
    struct Want {
        K kind;
        std::uint64_t turn;
        std::string text;
        const char* marks = "";
        std::uint32_t detail = 0, email = 0;
    };
    const std::vector<Want> want = {
        {K::UserPrompt, 1, "Look at the gate."},
        {K::AiText, 1, "It has two"},
        {K::Bus, 1, "nexus/birch\nThe hinge\n\nLook at it."},
        {K::AiText, 1, " hinges, one loose.", "continues"},
        {K::Tool, 1, "Read gate.txt"},
        {K::Notice, 1, "The model is model-b.", "answer"},
        {K::Notice, 1, "The tool failed.\nexit 1: no such file", "", 17},
        {K::Notice, 1, "casey@example.com is at its limit: acct-north goes on.", "", 0, 17},
        {K::Notice, 1, "The context was compacted.", "compaction"},
        {K::Notice, 1, "A mark past its end."},
        {K::UserPrompt, 2, "And the shed?"},
        {K::Bus, 2, "nexus/birch\nThe roof\n\nLook at it."},
        {K::AiText, 2, "The shed is dry."},
        {K::Bus, 3, "nexus/birch\nThe fence\n\nLook at it.", "peer"},
        {K::Tool, 3, "Read fence.txt", "peer"},
        {K::AiText, 3, "Tell casey the fence is done?", "peer"},
        {K::Notice, 3, "Of a kind v1 does not know."},
        {K::UserPrompt, 4, "Paint the shed."},
        {K::AiText, 4, "First the door"},
        {K::UserPrompt, 4, "In blue."},
        {K::Bus, 4, "nexus/birch\nThe paint\n\nLook at it."},
        {K::UserPrompt, 4, "The dark one."},
        {K::AiText, 4, ", then the walls, in blue.", "continues"},
        {K::Notice, 4, "The effort is low."},
        {K::AiText, 4, "All painted."},
    };
    check(s.transcript.size() == want.size(), "all since the /clear: " + std::to_string(s.transcript.size()));
    for (std::size_t i = 0; i < want.size() && i < s.transcript.size(); ++i) {
        const Item& it = s.transcript[i];
        const Want& w = want[i];
        const std::string marks = std::string(it.peer ? "peer" : "") + (it.continues ? "continues" : "") + (it.answer ? "answer" : "") +
                                  (it.compaction ? "compaction" : "");
        check(it.kind == w.kind && it.turn == w.turn && it.text == w.text && marks == w.marks && it.detail_start == w.detail &&
                  it.account_email_end == w.email && (it.at_ms != 0) == (w.text != "Of a kind v1 does not know."),
              "entry " + std::to_string(i) + " (" + w.text + "): turn " + std::to_string(it.turn) + ", " + marks);
    }
    check(s.next_turn == 6, "the next turn is v1's");
    // What a fresh conversation is told: the messages are another AI's, and no word of theirs is the person's.
    const std::string told = drivers::fresh_session_summary("alder", {s.transcript.begin(), s.transcript.end()}, "Go on.", false, false);
    check(told.find("The person: Look at the gate.") != std::string::npos && told.find("Message bus: nexus/birch") != std::string::npos &&
              told.find("Tool activity: Read gate.txt") != std::string::npos && told.find("The person: nexus/") == std::string::npos,
          "the summary says who said what: " + told);
}

void server_id() {
    const std::string id = v1_server_id(kFixtureEpoch);
    check(bus::is_guid_shape(id), "v1's server id is a GUID: " + id);
    check(id[14] == '8' && std::string("89ab").find(id[19]) != std::string::npos, "version 8, RFC 4122 variant");
    check(id == v1_server_id(kFixtureEpoch), "the same epoch gives the same id");
    check(id != v1_server_id("0000000000000001"), "another epoch gives another id");
    const std::string a = mint_v1_server_id(), b = mint_v1_server_id();
    check(bus::is_guid_shape(a) && a[14] == '4' && std::string("89ab").find(a[19]) != std::string::npos,
          "a minted id is a version 4 GUID: " + a);
    check(a != b, "two minted ids differ");
}

// v1 writes its notes file (and the epoch) only with its first note or wake: a v1 with sessions and none gets a
// minted id, never one shared by every such v1, and the receipt says so.
void no_epoch_mints() {
    TempDir t;
    const std::string v1 = t.path + "/v1";
    make_v1_with_sessions(v1);
    fs::remove(v1 + "/notes/notes");
    std::string ids[2];
    for (int i = 0; i < 2; ++i) {
        const std::string to = t.path + "/v2-" + std::to_string(i);
        ImportReport rep;
        const Status st = import(v1, to, rep);
        check(st.ok(), "a v1 with no notes imports: " + st.message);
        auto os = store::make_os_fs();
        std::unique_ptr<store::Store> s2;
        store::OpenOptions opts;
        opts.create_if_missing = false;
        store::Record meta;
        bus::BusState bs;
        if (store::Store::open(*os, to + "/store", opts, s2).is_ok() && s2->get_into("bus.meta", "state", meta)) {
            (void)bus::decode_meta(std::string(meta.value.begin(), meta.value.end()), bs);
        }
        check(bs.predecessors.size() == 1, "the predecessor is there");
        if (bs.predecessors.size() != 1) continue;
        ids[i] = bs.predecessors[0].guid;
        check(bus::is_guid_shape(ids[i]) && ids[i][14] == '4', "it is a minted version 4 GUID: " + ids[i]);
        check(ids[i] != v1_server_id("0"), "not one made from an epoch");
        bool said = false;
        for (const auto& [kind, line] : rep.notices) {
            said = said || (kind == "sessions" && line.find(ids[i]) != std::string::npos);
        }
        check(said, "the report's notice names the minted id");
        check(slurp(to + "/" + kImportReceiptName).find("notice\tsessions\t") != std::string::npos &&
                  slurp(to + "/" + kImportReceiptName).find(ids[i]) != std::string::npos,
              "the receipt records the minted id");
    }
    check(!ids[0].empty() && ids[0] != ids[1], "two such v1s (or two imports) never share one id");
}

void no_store() {
    TempDir t;
    const std::string v1 = t.path + "/v1", to = t.path + "/v2";
    fixture_put(v1 + "/nexus-config/accounts.json", fixture_accounts());
    fixture_put(v1 + "/nexus-config/ais.json", fixture_ais());
    ImportReport rep;
    check(import(v1, to, rep).ok(), "a v1 with no session store imports");
    const KindTally* tally = tally_of(rep, "sessions");
    check(tally != nullptr && tally->count == 0, "its sessions count is 0");
    check(!fs::exists(to + "/store"), "no v2 store is made");
}

// An AI the person stopped in v1 is stopped in v2, on the bus and in its session, also once the gate has given that
// session what v1 owed it: nothing of it may open a turn.
void stopped_stays_stopped() {
    TempDir t;
    const std::string v1 = t.path + "/v1", to = t.path + "/v2";
    V1StoreState st = fixture_store_for_gate();
    st.raw_applied["nexus:notify:cedar:goal"] = 1;     // of an AI with no session
    st.raw_applied["nexus:stopped:birch"] = 3;  // stopped, prompted, stopped again
    st.raw_applied["nexus:stopped:alder"] = 2;  // stopped, then prompted
    st.raw_applied["nexus:notify:alder:goal"] = 3;     // off, on, off again
    st.raw_applied["nexus:notify:alder:model"] = 2;    // off, then on
    st.raw_applied["nexus:notify:birch:stopped"] = 1;  // from before v1 split that kind, never carried
    make_v1_from(v1, st);
    std::string ais = fixture_ais();
    ais.insert(ais.rfind("]}"), R"(,{"name":"cedar","accounts":["acct-north"],"admin":false})");
    fixture_put(v1 + "/nexus-config/ais.json", ais);
    ImportReport rep;
    const Status imported = import(v1, to, rep);
    check(imported.ok(), "a v1 with a stopped AI imports: " + imported.message);
    GateOptions g;
    g.from = v1;
    g.to = to;
    GateReport gate;
    check(release_v1_gate(g, gate).ok() && gate.open_turns == 1, "and is released");
    auto os = store::make_os_fs();
    std::unique_ptr<store::Store> v2;
    store::OpenOptions opts;
    opts.create_if_missing = false;
    if (!store::Store::open(*os, to + "/store", opts, v2).is_ok()) {
        check(false, "the v2 store opens");
        return;
    }
    store::Record rec;
    bus::BusState bs;
    check(v2->get_into("bus.meta", "state", rec) &&
              bus::decode_meta(std::string(rec.value.begin(), rec.value.end()), bs).ok,
          "the registry decodes");
    const auto cedar = std::find_if(bs.ais.begin(), bs.ais.end(), [](const auto& ai) { return ai.name == "cedar"; });
    check(cedar != bs.ais.end() && !cedar->removed && cedar->ai_uid != 0, "an AI with no session is known to the bus: it is not new to its friends");
    check(bs.stopped.count("birch") == 1 && bs.stopped["birch"] == 0, "birch is stopped, since when not known");
    check(bs.stopped.count("alder") == 0, "alder, prompted since, is not");
    const auto muted = [&](const char* ai) {
        return v2->get_into(bus::kMutedKind, ai, rec) ? bus::decode_muted(std::string(rec.value.begin(), rec.value.end())) : 0;
    };
    check(muted("alder") == bus::bit(bus::NoteKind::Goal), "alder's friend notes: goal is off, model on again");
    check(muted("birch") == (bus::bit(bus::NoteKind::TurnEnded) | bus::bit(bus::NoteKind::SessionBroke) |
                                     bus::bit(bus::NoteKind::OffDuty)),
          "birch's old stopped is what it meant then");
    check(muted("cedar") == bus::bit(bus::NoteKind::Goal), "and what it turned off is kept");
    for (const auto& [sid, want] : {std::pair<const char*, bool>{"1", false}, {"2", true}}) {
        drivers::SessionSnapshot s;
        check(v2->get_into(drivers::DriverSessionManager::kSessionKind, sid, rec) &&
                  drivers::decode_session_record(store::ByteSpan(rec.value), s).is_ok() && !s.queue.empty(),
              std::string("session ") + sid + " holds what v1 owed it");
        check(s.stopped_by_person == want, std::string("session ") + sid + (want ? " is stopped" : " is not stopped"));
        check(std::none_of(s.queue.begin(), s.queue.end(), [](const auto& q) { return q.is_wake; }),
              "neither is told to go on: the one was not cut, the other the person stopped");
    }
}

// The session `id` of the import at `to`, read as v2 reads it.
drivers::SessionSnapshot session_of(const std::string& to, const std::string& id) {
    drivers::SessionSnapshot snap;
    auto os = store::make_os_fs();
    std::unique_ptr<store::Store> v2;
    store::OpenOptions opts;
    opts.create_if_missing = false;
    opts.read_only = true;
    check(store::Store::open(*os, to + "/store", opts, v2).is_ok(), "the v2 store opens");
    const auto rec = v2 ? v2->get(std::string(drivers::DriverSessionManager::kSessionKind), id) : std::nullopt;
    bool move_over = false;
    check(rec && drivers::SessionRecords(*v2).load(*rec, snap, move_over).is_ok(), "session " + id + " reads back");
    return snap;
}

// A session longer than one record of v2's store holds arrives whole and in order: each entry is a record of its own.
void too_long_is_no_length() {
    TempDir t;
    const std::string v1 = t.path + "/v1", to = t.path + "/v2";
    V1StoreState st = fixture_store();
    const std::size_t old = st.sessions[3].transcript.size();
    const std::string words(std::size_t{1} << 20, 'x');
    for (int i = 0; i < 70; ++i) {
        st.sessions[3].transcript.push_back(fixture_entry(i % 2 == 0 ? 0 : 1, std::to_string(i) + " " + words, kT0 + 10000 + static_cast<std::uint64_t>(i)));
    }
    make_v1_from(v1, st);
    ImportReport rep;
    const Status got = import(v1, to, rep);
    check(got.ok(), "a store with a session over 64 MiB imports: " + got.message);
    if (!got.ok()) return;
    const auto snap = session_of(to, "3");
    bool whole = snap.transcript.size() == old + 70;
    for (std::size_t i = 0; whole && i < 70; ++i) {
        whole = snap.transcript[old + i].text == std::to_string(i) + " " + words && snap.transcript[old + i].at_ms == kT0 + 10000 + i;
    }
    check(whole, "with every entry, in order, at its time (" + std::to_string(snap.transcript.size()) + ")");
    check(session_of(to, "1").transcript.size() == 6, "the other sessions are whole");
    // As v2's own server keeps one: the first open has nothing to move over.
    auto os = store::make_os_fs();
    std::unique_ptr<store::Store> v2;
    store::OpenOptions opts;
    opts.create_if_missing = false;
    opts.read_only = true;
    check(store::Store::open(*os, to + "/store", opts, v2).is_ok(), "the v2 store opens");
    for (const char* id : {"1", "2", "3"}) {
        const auto rec = v2->get(std::string(drivers::DriverSessionManager::kSessionKind), id);
        drivers::SessionSnapshot read;
        bool move_over = true;
        check(rec && drivers::SessionRecords(*v2).load(*rec, read, move_over).is_ok() && !move_over,
              std::string("session ") + id + "'s transcript is a log, not in its record");
    }
}

// What no record can hold is refused by the session's number and AI and the size, and nothing is made.
void too_long_an_entry_refuses() {
    TempDir t;
    const std::string v1 = t.path + "/v1", to = t.path + "/v2";
    V1StoreState st = fixture_store();
    st.sessions[3].transcript.push_back(fixture_entry(1, std::string(static_cast<std::size_t>(store::kMaxValueBytes), 'x'), kT0));
    make_v1_from(v1, st);
    ImportReport rep;
    const Status got = import(v1, to, rep);
    check(got.ok() && std::any_of(rep.notices.begin(), rep.notices.end(), [](const auto& n) {
              return n.second.find(std::string(kCameWithout) + "session 3 of ") == 0 && n.second.find("an entry comes with its beginning only: number 3, of 67108864 bytes") != std::string::npos;
          }),
          "an entry no record holds comes with its beginning, and that is said: " + got.message);

    TempDir t2;
    const std::string v1_waiting = t2.path + "/v1", to_waiting = t2.path + "/v2";
    V1StoreState waiting = fixture_store();
    // Under the limit as v1 has them, over it in v2's record, where a line end takes two bytes.
    waiting.sessions[1].queue.assign(1, std::string(static_cast<std::size_t>(store::kMaxValueBytes) / 2 + 1, '\n'));
    make_v1_from(v1_waiting, waiting);
    const Status unsent = import(v1_waiting, to_waiting, rep);
    check(unsent.code == StatusCode::Refused &&
              unsent.message.find("v1 session 1 of alder with its waiting prompts is 6711") != std::string::npos,
          "so are waiting prompts no record holds: " + unsent.message);
    check(!fs::exists(to_waiting), "and --to is never made for them");

    // A session that would fit now and not after a restart added to it: refused a mebibyte before the limit, and not sooner.
    constexpr std::size_t most = static_cast<std::size_t>(store::kMaxValueBytes) - (std::size_t{1} << 20);
    for (const bool over : {false, true}) {
        TempDir t3;
        V1StoreState near = fixture_store();
        near.sessions[1].queue.assign(1, std::string(over ? most : most - 64 * 1024, 'x'));
        make_v1_from(t3.path + "/v1", near);
        const Status st = import(t3.path + "/v1", t3.path + "/v2", rep);
        check(over ? st.code == StatusCode::Refused && st.message.find("over the " + std::to_string(most)) != std::string::npos : st.ok(),
              std::string(over ? "just over it" : "just under it") + ": " + st.message);
    }
}

// What stands before a /clear (v1's entry of kind 4) stays in v1, as v1's own server shows it no more: the tab begins after
// it, a session cleared and not answered since has no reply, and a message held before it is held no more.
void cleared_stays_cleared() {
    TempDir t;
    const std::string v1 = t.path + "/v1", to = t.path + "/v2";
    V1StoreState st = fixture_store();
    auto& alder = st.sessions[1].transcript;
    alder.insert(alder.begin() + 4, fixture_entry(4, "Context cleared.", kT0 + 3500));
    alder.insert(alder.begin() + 2, fixture_entry(4, "Context cleared.", kT0 + 2100));  // an earlier one
    const std::string held = "nx-2-99999999999999999999999999999999";
    V1Entry before = fixture_entry(5, "nexus/birch\nOld seeds\n\nForget these.", kT0 + 100);
    before.bus_prompt = "Nexus message from birch (id " + held + ")\nSent: 2026-09-21T13:40:00Z\n\nOld seeds";
    alder.insert(alder.begin(), before);
    st.raw_applied["nexus:held:1:" + held] = 1;
    for (const std::uint64_t id : {2, 3}) st.sessions[id].transcript.push_back(fixture_entry(4, "Context cleared.", kT0 + 5500));
    make_v1_from(v1, st);
    ImportReport rep;
    const Status got = import(v1, to, rep);
    check(got.ok(), "a store with cleared sessions imports: " + got.message);
    if (!got.ok()) return;
    check(std::any_of(rep.notices.begin(), rep.notices.end(), [&](const auto& n) {
              return n.second == std::string(kCameWithout) + "8 entries from before the last /clear of 3 tabs: v1 shows them no more, and they stay in its store, " +
                                     fs::canonical(v1).string() + "/store: session 1 of alder 5, session 2 of birch 1, session 3 of alder (\"old-work\") 2";
          }), "what stays behind is named: the tabs, how many entries, and where they are");
    check(std::any_of(rep.notices.begin(), rep.notices.end(), [](const auto& n) {
              return n.first == "bus_messages" && n.second == std::string(kCameWithout) + "session 1 of alder: 1 message a /clear put behind it before it was "
                                                              "given: v1 gives it no more, and its words stay in v1's store";
          }), "and the message that waited behind it");
    const auto a = session_of(to, "1");
    check(a.transcript.size() == 2 && a.transcript[0].peer && a.transcript[0].text == fixture_bus_entry().text,
          "alder's tab begins after its last /clear (" + std::to_string(a.transcript.size()) + " entries)");
    check(session_of(to, "2").transcript.size() == 1, "birch's has what v1's log added after its clear, and no more");
    check(session_of(to, "3").transcript.empty(), "one cleared last of all is empty");
    auto os = store::make_os_fs();
    std::unique_ptr<store::Store> v2;
    store::OpenOptions opts;
    opts.create_if_missing = false;
    opts.read_only = true;
    check(store::Store::open(*os, to + "/store", opts, v2).is_ok(), "the v2 store opens");
    store::Record rec;
    check(v2 && !v2->get_into(std::string(kV1GatedMailKind), held, rec) && !v2->get_into("bus.msg", held, rec),
          "a message held before the /clear is not held for alder");
    bus::BusState bs;
    check(v2 && v2->get_into("bus.meta", "state", rec) &&
              bus::decode_meta(std::string(rec.value.begin(), rec.value.end()), bs).ok, "the registry decodes");
    for (const auto& s : bs.sessions) {
        if (s.id == 3) check(!s.has_replied, "a session with no answer since its clear has not replied");
        if (s.id != 3) check(s.has_replied, "one with an answer since has");
    }
}

// An imported session going on with another harness keeps none of the old one's: its model and effort go
// with it, as settle_account clears them (engine.cpp).
void harness_change_drops_model_and_effort() {
    TempDir t;
    const std::string v1 = t.path + "/v1", to = t.path + "/v2";
    make_v1_with_sessions(v1);
    std::string ais = slurp(v1 + "/nexus-config/ais.json");
    const std::string alder_accts = "{\"name\":\"alder\",\"accounts\":[\"acct-north\"]";
    check(ais.find(alder_accts) != std::string::npos, "the fixture has alder on acct-north");
    ais.replace(ais.find(alder_accts), alder_accts.size(), "{\"name\":\"alder\",\"accounts\":[\"acct-south\"]");
    fixture_put(v1 + "/nexus-config/ais.json", ais);
    std::string accts = slurp(v1 + "/nexus-config/accounts.json");
    const std::string north = "{\"name\":\"acct-north\"";
    check(accts.find(north) != std::string::npos, "the fixture names acct-north");
    accts.replace(accts.find(north), north.size(), "{\"name\":\"acct-south\",\"provider\":\"codex\",\"billing\":\"subscription\"},{\"name\":\"acct-north\"");
    fixture_put(v1 + "/nexus-config/accounts.json", accts);
    ImportReport rep;
    const Status imported = import(v1, to, rep);
    check(imported.ok(), "a v1 whose AI moved accounts imports: " + imported.message);
    check(std::any_of(rep.notices.begin(), rep.notices.end(), [](const auto& n) {
              return n.second == std::string(kCameWithout) + "session 1 of alder: its model and effort are not set: v1 had the model model-a the effort medium for "
                                                              "claude, and its account acct-south is of codex";
          }), "what was set for the old harness is named");
    if (!imported.ok()) return;
    auto os = store::make_os_fs();
    std::unique_ptr<store::Store> v2;
    store::OpenOptions opts;
    opts.create_if_missing = false;
    check(store::Store::open(*os, to + "/store", opts, v2).is_ok(), "the v2 store opens");
    if (!v2) return;
    const auto records = v2->list(std::string(drivers::DriverSessionManager::kSessionKind));
    std::map<std::string, drivers::SessionSnapshot> snaps;
    for (const auto& r : records) {
        drivers::SessionSnapshot snap;
        bool move_over = false;
        check(drivers::SessionRecords(*v2).load(r, snap, move_over).is_ok(), "the record decodes");
        snaps[r.key] = snap;
    }
    const auto& a = snaps["1"];
    check(a.config.harness == drivers::Harness::Codex, "alder's session goes on with the new harness");
    check(a.config.account == "acct-south", "on the new account");
    check(a.config.model.empty() && a.config.effort.empty(),
          "the old harness's model and effort go with it, as settle_account clears them");
    const auto& b = snaps["2"];
    check(b.config.harness == drivers::Harness::Claude, "birch's session keeps its harness");
    check(b.config.model.empty() && b.config.effort.empty(), "with nothing to clear");
}
// Before v1 is ended the import is asked (ImportOptions::look_only) what it would refuse: each refusal of v1's store once, as the import
// itself says it, and nothing is written in either case.
void looked_at_first() {
    const auto put32 = [](std::vector<std::uint8_t>& b, std::size_t at, std::uint32_t v) {
        for (std::size_t i = 0; i < 4; ++i) b[at + i] = static_cast<std::uint8_t>(v >> (8 * i));
    };
    using Bytes = std::vector<std::uint8_t>;
    const Bytes payload = encode_v1_snapshot_payload(fixture_store());
    const Bytes good = encode_v1_snapshot_file(10000, payload);
    const auto with = [&](const std::function<void(Bytes&)>& change) {
        Bytes b = good;
        change(b);
        return b;
    };
    V1Change append;
    append.kind = V1Change::Kind::Append;
    append.entry = fixture_entry(1, "Record", kT0);
    const Bytes next = encode_v1_log_record(10001, encode_v1_record_payload(2, {append}));
    const auto record = [&](const std::function<void(Bytes&)>& change) {
        Bytes p = encode_v1_record_payload(2, {append});
        change(p);
        return encode_v1_log_record(10001, p);
    };
    Bytes later = encode_v1_log_record(10002, encode_v1_record_payload(2, {append}));
    struct Case {
        const char* what;
        Bytes snapshot, log;
        const char* says;   // empty: it is taken
        bool no_log = false;
    };
    const Case cases[] = {
        {"a whole store", good, next, ""},
        {"no records since", good, {}, ""},
        {"a snapshot cut in its header", Bytes(good.begin(), good.begin() + 20), next, "truncated"},
        {"a snapshot with another magic", with([](Bytes& b) { b[0] ^= 1; }), next, "magic or header format"},
        {"a snapshot of another file format", with([&](Bytes& b) { put32(b, 4, 2); }), next, "magic or header format"},
        {"a snapshot of record 0", encode_v1_snapshot_file(0, payload), next, "seq 0"},
        {"a snapshot cut at its end", Bytes(good.begin(), good.end() - 1), next, "length mismatch"},
        {"a snapshot with a checksum of 0", with([&](Bytes& b) { put32(b, 20, 0); }), next, "CRC-32C mismatch"},
        {"a snapshot with a byte changed", with([](Bytes& b) { b.back() ^= 1; }), next, "CRC-32C mismatch"},
        {"a snapshot payload of a newer format", encode_v1_snapshot_file(10000, [&] { Bytes p = payload; p[0] = 9; p[1] = 9; return p; }()), next, "store/snapshot payload"},
        {"a record of a newer format", good, record([](Bytes& p) { p[0] = 9; p[1] = 9; }), "store/log record 10001"},
        {"a change of an unknown kind", good, record([](Bytes& p) { p[14] = 9; }), "is of kind 9"},
        {"a record for no session", good, record([](Bytes& p) { p[2] = 0; }), "store/log record 10001"},
        {"a record cut inside", good, record([](Bytes& p) { p.resize(p.size() - 3); }), "store/log record 10001"},
        {"a record missing", good, later, "store/log"},
        {"no log beside the snapshot", good, {}, "store/log is not", true},
    };
    for (const Case& c : cases) {
        TempDir t;
        const std::string v1 = t.path + "/v1", what = c.what, wanted = c.says;
        make_v1_with_sessions(v1);
        fixture_put(v1 + "/store/snapshot", std::string(c.snapshot.begin(), c.snapshot.end()));
        fixture_put(v1 + "/store/log", std::string(c.log.begin(), c.log.end()));
        if (c.no_log) fs::remove(v1 + "/store/log");
        ImportReport rep;
        ImportOptions o;
        o.from = v1;
        o.to = t.path + "/v2";
        o.look_only = true;
        const Status looked = run_import(o, rep);
        check(!fs::exists(o.to), what + ": the look writes nothing");
        o.look_only = false;
        const Status got = run_import(o, rep);
        check(looked.ok() == wanted.empty() && looked.message.find(wanted) != std::string::npos, what + ", looked at: " + looked.message);
        check(got.ok() == looked.ok() && got.message == looked.message, what + ": the import says the same: " + got.message);
    }
}

// v1 writes while it is looked at: a healthy one is not refused for that, and a damaged one is all the same. An import refuses to take
// what never stood still.
void looked_at_while_it_writes() {
    struct Writes final : ImportObserver {
        std::string v1;
        int n = 0;
        void on_step(std::string_view step, std::string_view kind) override {
            // After the last kind has read, and before it is compared: v1 replaces its notes, and appends to its log.
            if (step != "read_kind" || kind != "secrets") return;
            fixture_put(v1 + "/notes/notes.new", "nexus-notes 1\n4:next" + std::string("1:") + std::to_string(++n % 10));
            fs::rename(v1 + "/notes/notes.new", v1 + "/notes/notes");
        }
    };
    V1Change append;
    append.kind = V1Change::Kind::Append;
    append.entry = fixture_entry(1, "Record", kT0);
    const auto rec = encode_v1_log_record(10001, encode_v1_record_payload(2, {append}));
    const std::string whole(rec.begin(), rec.end());
    const auto good = encode_v1_snapshot_file(10000, encode_v1_snapshot_payload(fixture_store()));
    for (const bool damaged : {false, true}) {
        for (const std::string& log : {whole, whole.substr(0, whole.size() - 5)}) {     // and one that is being appended to
            TempDir t;
            Writes writes;
            writes.v1 = t.path + "/v1";
            make_v1_with_sessions(writes.v1);
            std::string snapshot(good.begin(), good.end());
            if (damaged) snapshot[30] = static_cast<char>(snapshot[30] ^ 1);
            fixture_put(writes.v1 + "/store/snapshot", snapshot);
            fixture_put(writes.v1 + "/store/log", log);
            fixture_put(writes.v1 + "/notes/notes", "nexus-notes 1\n4:next1:0");
            ImportOptions o;
            o.from = writes.v1;
            o.to = t.path + "/v2";
            o.observer = &writes;
            o.look_only = true;
            ImportReport rep;
            const Status looked = run_import(o, rep);
            if (damaged) {
                check(!looked.ok() && looked.message.find("CRC-32C mismatch") != std::string::npos, "a damaged store is named though v1 writes: " + looked.message);
                continue;
            }
            check(looked.ok() && writes.n >= o.snapshot_attempts, "a healthy v1 that writes is not refused: " + looked.message);
            check(std::any_of(rep.notices.begin(), rep.notices.end(), [](const auto& n) { return n.second.find("not all at one moment") != std::string::npos; }),
                  "and that it never stood still is said");
            o.look_only = false;
            check(run_import(o, rep).code == StatusCode::ConcurrentV1Mutation && !fs::exists(o.to), "an import does not take it");
        }
    }
}

// A session v1 closed for good, before it archived them, with a prompt that never went: named, by its tab and where the words are. And an
// archived one with no name, which v1 lists by its first prompt, though a /clear put that behind it.
void closed_for_good() {
    TempDir t;
    const std::string v1 = t.path + "/v1", to = t.path + "/v2";
    V1StoreState st = fixture_store();
    st.sessions[3].info.archived = false;
    st.sessions[3].info.archived_ms = 0;
    st.sessions[3].queue = {"Count them again."};
    V1Session& nameless = st.sessions[4] = st.sessions[3];
    nameless.id = 4;
    nameless.queue.clear();
    nameless.info.name.clear();
    nameless.info.archived = true;
    nameless.info.archived_ms = kT0;
    nameless.transcript = {fixture_entry(0, "  Sort the pots by size, and then put every one of them away.\nBy the wall.", kT0), fixture_entry(4, "Context cleared.", kT0 + 1)};
    st.next_session = 5;
    make_v1_from(v1, st);
    ImportReport rep;
    const Status got = import(v1, to, rep);
    check(got.ok(), "imports: " + got.message);
    check(std::any_of(rep.notices.begin(), rep.notices.end(), [](const auto& n) {
              return n.second == std::string(kCameWithout) + "session 3 of alder (\"old-work\"): it was closed for good with unsent prompts: 1 prompt. v1 never opens it "
                                                              "again, and their words stay in v1's store";
          }), "the tab and where the words are");
    auto os = store::make_os_fs();
    std::unique_ptr<store::Store> v2;
    store::OpenOptions opts;
    opts.create_if_missing = false;
    opts.read_only = true;
    store::Record rec;
    store::SchemaVersion version;
    store::AdditiveRecordView facts;
    check(store::Store::open(*os, to + "/store", opts, v2).is_ok() && v2->get_into(kV1SessionFactsKind, "4", rec) &&
              store::AdditiveRecordView::parse(store::ByteSpan(rec.value), version, facts).is_ok() &&
              facts.str(5).value_or("") == "Sort the pots by size, and then put every one of\u2026",
          "it is listed by the first prompt v1 lists it by");
}

// v1's log against its snapshot of record 10000 (v1.0.80 src/store/journal.h, "Open recovers"). The counter's reading of the same:
// app/tests/engine_import_accept_log_test.py.
void log_and_snapshot() {
    const std::uint64_t at = 10000;
    const auto whole = [](std::uint64_t seq) {
        V1Change append;
        append.kind = V1Change::Kind::Append;
        append.entry = fixture_entry(1, "Record " + std::to_string(seq), kT0 + seq);
        const auto rec = encode_v1_log_record(seq, encode_v1_record_payload(2, {append}));
        return std::string(rec.begin(), rec.end());
    };
    const auto broken = [&](std::uint64_t seq) {
        std::string rec = whole(seq);
        rec.back() = static_cast<char>(rec.back() ^ 0x5a);
        return rec;
    };
    // A change of a kind nobody here knows: what it says is not passed over.
    const auto strange = [&](std::uint64_t seq) {
        V1Change append;
        append.kind = V1Change::Kind::Append;
        append.entry = fixture_entry(1, "Record", kT0 + seq);
        auto payload = encode_v1_record_payload(2, {append, append});
        payload[1 + 1 + 8 + 4] = 9;
        const auto rec = encode_v1_log_record(seq, payload);
        return std::string(rec.begin(), rec.end());
    };
    const auto torn = [&](std::uint64_t seq) { return whole(seq).substr(0, whole(seq).size() - 3); };
    struct Case {
        const char* what;
        std::string log, refused, notice;   // what the refusal says, or the notice; both empty: a healthy store
        std::uint64_t replayed;
    };
    const std::string kTorn = "that are no whole record, as after a crash", kHeld = "Nothing is lost";
    const Case cases[] = {
        {"an empty log", "", "", "", 0},
        {"a log that goes on from the snapshot", whole(at + 1) + whole(at + 2), "", "", 2},
        {"a log older than the snapshot that goes on past it", whole(at - 1) + whole(at) + whole(at + 1), "", "", 1},
        {"a torn end", whole(at + 1) + torn(at + 2), "", kTorn, 1},
        {"a last record whose sum is wrong", whole(at + 1) + broken(at + 2), "", kTorn, 1},
        {"the only record torn", torn(at + 1), "", kTorn, 0},
        {"damage inside what the snapshot holds", whole(at - 2) + broken(at - 1) + whole(at), "", kHeld, 0},
        {"the first record broken, a whole one behind it", broken(at + 1) + whole(at + 2),
         "store/log is damaged at byte 0, its first record, with whole records behind the damage, up to record 10002", "", 0},
        {"broken in the middle", whole(at + 1) + broken(at + 2) + whole(at + 3),
         "store/log is damaged at byte " + std::to_string(whole(at + 1).size()) +
             ", after record 10001, with whole records behind the damage, up to record 10003", "", 0},
        {"a change this does not know", whole(at + 1) + strange(at + 2), "store/log record 10002: its change 1 of 2 is of kind 9, which this import does not know", "", 0},
        {"a log that ends before the snapshot", whole(at - 9) + whole(at - 8),
         "store/log ends at record 9992, and its store/snapshot stands for records up to 10000", "", 0},
        {"the same, torn at its end", whole(at - 9) + torn(at - 8), "store/log ends at record 9991", "", 0},
        {"the same, its first record broken", broken(at - 9) + whole(at - 8), "store/log ends at record 9992", "", 0},
    };
    for (const Case& c : cases) {
        TempDir t;
        const std::string v1 = t.path + "/v1", to = t.path + "/v2", what = c.what;
        make_v1_with_sessions(v1);
        const auto snap = encode_v1_snapshot_file(at, encode_v1_snapshot_payload(fixture_store()));
        fixture_put(v1 + "/store/snapshot", std::string(snap.begin(), snap.end()));
        fixture_put(v1 + "/store/log", c.log);
        V1StoreState read;
        const std::vector<std::uint8_t> log(c.log.begin(), c.log.end());
        const Status parsed = parse_v1_store_bytes(snap, true, log, true, read);
        ImportReport rep;
        const Status st = import(v1, to, rep);
        if (!c.refused.empty()) {
            check(!parsed.ok() && st.code == StatusCode::Refused && st.message.find(c.refused) != std::string::npos,
                  what + " refuses, naming the file and the place: " + st.message);
            check(!fs::exists(to), "and --to is never made");
            continue;
        }
        check(parsed.ok() && st.ok(), what + " imports: " + st.message);
        check(read.replayed_records == c.replayed, what + ": " + std::to_string(read.replayed_records) + " records after the snapshot");
        std::string said;
        for (const auto& [kind, line] : rep.notices) {
            if (line.find("store/log") != std::string::npos) said += line;
        }
        check(c.notice.empty() ? said.empty() : said.find(c.notice) != std::string::npos, what + " says: " + said);
    }
}
void bad_store_refuses() {
    TempDir t;
    const std::string v1 = t.path + "/v1";
    make_v1_with_sessions(v1);
    std::string snap = slurp(v1 + "/store/snapshot");
    snap[snap.size() / 2] = static_cast<char>(snap[snap.size() / 2] ^ 0x5a);
    fixture_put(v1 + "/store/snapshot", snap);
    ImportReport rep;
    Status st = import(v1, t.path + "/v2a", rep);
    check(st.code == StatusCode::Refused && st.message.find("session store") != std::string::npos,
          "a damaged snapshot refuses, naming what it is: " + st.message);
    check(!fs::exists(t.path + "/v2a"), "and --to is never made");

    make_v1_with_sessions(v1);
    fs::remove(v1 + "/store/log");
    st = import(v1, t.path + "/v2c", rep);
    check(st.code == StatusCode::Refused && st.message.find("store/log") != std::string::npos,
          "a snapshot without its log refuses, as v1 does: " + st.message);
    check(!fs::exists(t.path + "/v2c"), "and --to is never made");
    fixture_put(v1 + "/store/log", "");

    V1StoreState odd = fixture_store();
    odd.sessions[2].info.harness = "typewriter";
    const auto good = encode_v1_snapshot_file(1, encode_v1_snapshot_payload(odd));
    fixture_put(v1 + "/store/snapshot", std::string(good.begin(), good.end()));
    st = import(v1, t.path + "/v2b", rep);
    check(st.ok() && std::any_of(rep.notices.begin(), rep.notices.end(), [](const auto& n) {
              return n.second.find(kCameWithout) == 0 && n.second.find("typewriter") != std::string::npos;
          }),
          "a session whose harness v2 has no driver for comes to be read, archived: " + st.message);
    {
        const auto os = store::make_os_fs();
        std::unique_ptr<store::Store> db;
        store::OpenOptions ro;
        ro.create_if_missing = false;
        ro.read_only = true;
        check(store::Store::open(*os, t.path + "/v2b/store", ro, db).is_ok(), "the v2 store opens");
        const auto rec = db ? drivers::whole_session_record(*db, "2") : std::nullopt;
        drivers::SessionSnapshot kept;
        check(rec && drivers::decode_session_record(store::ByteSpan(rec->value), kept).is_ok() && !kept.transcript.empty() &&
                  kept.vendor_session_id.empty(),
              "with all that was said in it");
    }
    // One of no AI, which nobody could be shown: named with how much was said in it, and every other one comes.
    V1StoreState nobodys = fixture_store();
    nobodys.sessions[2].info.ai_name.clear();
    const auto of_none = encode_v1_snapshot_file(1, encode_v1_snapshot_payload(nobodys));
    fixture_put(v1 + "/store/snapshot", std::string(of_none.begin(), of_none.end()));
    st = import(v1, t.path + "/v2e", rep);
    check(st.ok() && std::any_of(rep.notices.begin(), rep.notices.end(), [](const auto& n) {
              return n.second.find(kCameWithout) == 0 && n.second.find("names no AI") != std::string::npos;
          }),
          "a session that names no AI is named, and the import goes on: " + st.message);
    {
        const auto os = store::make_os_fs();
        std::unique_ptr<store::Store> db;
        store::OpenOptions ro;
        ro.create_if_missing = false;
        ro.read_only = true;
        check(store::Store::open(*os, t.path + "/v2e/store", ro, db).is_ok() && drivers::whole_session_record(*db, "1") &&
                  !drivers::whole_session_record(*db, "2"),
              "the others are there");
    }
    // All that is wrong is said at once.
    fixture_put(v1 + "/nexus-config/ais.json", "{");
    fs::remove(v1 + "/store/log");
    st = import(v1, t.path + "/v2d", rep);
    check(st.code == StatusCode::Refused && st.message.find("store/log") != std::string::npos && st.message.find("ais.json") != std::string::npos,
          "two faults are both named: " + st.message);
}


// Stella's first morning: five live sessions the person named (Garden), five their harness named (Field),
// and five archived ones the person named (Winter). The first prompt is "Plant something." and is not the name.
void stella_morning_titles() {
    TempDir t;
    const std::string v1 = t.path + "/v1", to = t.path + "/v2";
    V1StoreState st;
    st.next_session = 16;
    const char* seats[5] = {"claude", "codex", "grok", "muse", "antigravity"};
    for (unsigned i = 0; i < 5; ++i) {
        for (unsigned row = 0; row < 3; ++row) {
            const unsigned sid = i + 1 + row * 5;
            V1Session& s = st.sessions[sid];
            s.id = sid;
            s.info.ai_name = "alder";
            s.info.harness = seats[i];
            s.info.account = "acct-north";
            const std::string label =
                std::string(row == 0 ? "Garden " : row == 1 ? "Field " : "Winter ") + std::to_string(sid);
            if (row != 1) s.info.name = label;
            s.info.harness_name = row == 1 ? label : "Automatic";
            s.info.prompt_name = "Plant something";
            if (row != 0) {
                s.transcript.push_back(fixture_entry(0, "Plant something.", kT0 + 1000));
                s.transcript.push_back(fixture_entry(1, "grew", kT0 + 2000));
                s.driver.next_turn = 2;
            }
            if (row == 2) {
                s.info.closed = true;
                s.info.archived = true;
                s.info.archived_ms = kT0 + 4000;
            }
        }
    }
    make_v1_from(v1, st);
    ImportReport rep;
    const Status imported = import(v1, to, rep);
    check(imported.ok(), "the morning imports: " + imported.message);
    auto os = store::make_os_fs();
    std::unique_ptr<store::Store> db;
    store::OpenOptions opts;
    opts.create_if_missing = false;
    check(store::Store::open(*os, to + "/store", opts, db).is_ok() && db, "the morning store opens");
    if (!db) return;
    for (unsigned i = 0; i < 5; ++i) {
        for (unsigned row = 0; row < 3; ++row) {
            const unsigned sid = i + 1 + row * 5;
            const std::string key = std::to_string(sid);
            const std::string label =
                std::string(row == 0 ? "Garden " : row == 1 ? "Field " : "Winter ") + key;
            store::Record own;
            const bool has = db->get_into(nexus::app::sync::kKindSessionName, key, own);
            const std::string stored = has ? std::string(own.value.begin(), own.value.end()) : std::string();
            if (row == 1) check(!has, "a harness-named session has no person's name: " + key);
            else check(has && stored == label, "the person's name is session_name " + key + " got " + stored);
        }
    }
    check(nexus::app::sync::note_imported_session_names(*db).is_ok(), "the harness names are kept");
    for (unsigned i = 0; i < 5; ++i) {
        for (unsigned row = 0; row < 3; ++row) {
            const unsigned sid = i + 1 + row * 5;
            const std::string key = std::to_string(sid);
            const std::string label =
                std::string(row == 0 ? "Garden " : row == 1 ? "Field " : "Winter ") + key;
            const std::string shown = nexus::app::sync::read_session_name(*db, key);
            check(shown == label, "the menu name is " + label + " got " + shown);
        }
    }
}

}  // namespace

int main() {
    entry_time_codec();
    instances();
    sessions_end_to_end();
    every_kind_of_entry();
    server_id();
    no_epoch_mints();
    no_store();
    harness_change_drops_model_and_effort();
    log_and_snapshot();
    closed_for_good();
    looked_at_first();
    looked_at_while_it_writes();
    bad_store_refuses();
    stopped_stays_stopped();
    too_long_is_no_length();
    too_long_an_entry_refuses();
    cleared_stays_cleared();
    stella_morning_titles();
    if (failures != 0) {
        std::fprintf(stderr, "app_migration_importer_sessions_test: %d check(s) failed\n", failures);
        return 1;
    }
    std::printf("app_migration_importer_sessions_test: all checks passed\n");
    return 0;
}

// Row 5.3: the engine opens what the importer wrote, and reads v1's sessions from it as its own.
//
// - a made-up v1 with three sessions (app/migration/tests/importer_v1_fixture.h) imports and the engine opens it
// - the driver manager holds every session, each transcript whole with every entry's time
// - the bus holds the three sessions under v1's ids and opens no new one for alder or birch
// - the engine mints its own server id at that first open, keeps v1's as the predecessor, and stamps the imported
//   sessions with its own id; the time of each entry is still in the record it re-wrote
// - a message to <v1 server id>.1 reaches session 1: v1's identities resolve through the predecessor
// - a reply to the message v1 gave alder (reply_to its v1 id) reaches birch's session
// - the board lists the imported notes and reads the imported file whole
// - while v1 may still be running, what v1 itself still does stays out of v2: alder's timer does not fire at its time
//   (the clock is an argument), the person's queued prompt is not in the driver's queue, and nothing is given to a
//   driver from v1's held mail (the gate releases them once v1 is confirmed stopped: engine_import_release_test.cpp)
// - a second open keeps the same server id
// - a window is given each entry of a conversation as what it is: another AI's message as a message, which hide mode hides, and a
//   tool's line as one; a message v1 held is there once, and not before the AI is given it
#include "app/engine/import_hold.h"
#include "app/engine/engine.h"
#include "app/broker/board_bus_host.h"
#include "app/bus/traits.h"
#include "app/drivers/sessions.h"
#include "app/migration/importer.h"
#include "app/migration/importer_gate.h"
#include "app/migration/importer_v1_state.h"
#include "app/migration/tests/importer_v1_fixture.h"
#include "app/sync/sync.h"
#include "app/sync/transcript_log.h"

#include <fstream>
#include <cstdio>
#include <filesystem>
#include <string>
#include <vector>

#include <limits.h>
#include <stdlib.h>
#include <unistd.h>

namespace fs = std::filesystem;
namespace mig = nexus::app::migration;

namespace {

int failures = 0;

void check(bool cond, const std::string& what) {
    if (!cond) {
        std::fprintf(stderr, "CHECK failed: %s\n", what.c_str());
        ++failures;
    }
}

// What the engine gives a window of the import, released, for each kind of entry v1 writes.
void given_to_a_window(const std::string& base) {
    namespace sync = nexus::app::sync;
    using Kind = sync::SyncedTranscriptKind;
    const std::string v1 = base + "/all-v1", to = base + "/all-v2";
    mig::V1StoreState st1 = mig::testing::fixture_store_whole();
    mig::testing::add_every_entry(st1, 4);
    mig::testing::make_v1_whole(v1, st1);
    mig::ImportOptions o;
    o.from = v1;
    o.home_dir = v1 + "-home";
    fs::create_directories(o.home_dir);
    o.to = to;
    mig::ImportReport rep;
    auto done = mig::run_import(o, rep);
    check(done.ok(), "the import of every kind succeeds: " + done.message);
    mig::GateOptions g;
    g.from = v1;
    g.to = to;
    mig::GateReport released;
    done = mig::release_v1_gate(g, released);
    check(done.ok(), "and its release: " + done.message);
    nexus::app::bus::ManualClock clock(mig::testing::kT0 + 20'000'000);
    nexus::app::engine::EngineConfig cfg;
    cfg.state_dir = to;  // held, as at the switch: no AI starts
    cfg.allow_window_prompt = [](const std::string&, const std::string&) { return true; };
    cfg.clock_override = &clock;
    nexus::app::engine::UnifiedServerEngine eng(cfg);
    const auto opened = eng.open(false);
    check(opened.ok(), "the engine opens it: " + opened.what);
    if (!opened.ok()) return;
    (void)eng.tick_bus();
    std::uint64_t open_turn = 0;
    std::vector<sync::SyncedTranscriptEntry> got;
    check(sync::read_session_transcript(eng.store(), 4, open_turn, got), "a window is given the conversation");
    const Kind want[] = {Kind::Person, Kind::Ai, Kind::Bus, Kind::Ai, Kind::Tool, Kind::CommandNotice, Kind::CommandNotice, Kind::CommandNotice,
                         Kind::CommandNotice, Kind::CommandNotice, Kind::Person, Kind::Bus, Kind::Ai, Kind::Bus, Kind::Tool, Kind::Ai,
                         Kind::CommandNotice, Kind::Person, Kind::Ai, Kind::Person, Kind::Bus, Kind::Person, Kind::Ai,
                         Kind::CommandNotice, Kind::Ai};
    check(got.size() == std::size(want), "all of it: " + std::to_string(got.size()));
    std::size_t hidden = 0, folded = 0;
    for (std::size_t i = 0; i < got.size() && i < std::size(want); ++i) {
        const std::string which = "entry " + std::to_string(i) + " (" + got[i].text + ")";
        check(got[i].kind == want[i], which + " is of its kind");
        check(got[i].kind != Kind::Person || got[i].text.rfind("nexus/", 0) != 0, which + " is no word of the person's");
        const bool shows = sync::fold_shows_peer_reply(got[i], i + 1 < got.size() ? &got[i + 1] : nullptr, open_turn);
        hidden += !sync::transcript_visible_in(sync::TranscriptView::HideBus, got[i], shows);
        folded += !sync::transcript_visible_in(sync::TranscriptView::FoldPeers, got[i], shows);
    }
    if (got.size() == std::size(want)) {
        check(got[3].continues && got[22].continues && !got[1].continues && !got[12].continues && !got[15].continues && !got[18].continues,
              "only the words a message or the person cut go on");
        check(!got[24].continues && got[24].turn_id == got[22].turn_id, "what v1 stored as a block of its own after a notice is one");
        check(got[17].turn_id == got[22].turn_id && got[19].turn_id == got[22].turn_id, "and are of the turn they were cut in");
        check(got[5].answer && got[6].detail_start == 17 && got[7].account_email_end == 17 && got[8].compaction && got[9].detail_start == 0,
              "the notices have their marks");
        check(got[13].peer && got[14].peer && got[15].peer && !got[2].peer, "peer talk is that");
    }
    check(hidden == 4, "hide mode hides the four messages: " + std::to_string(hidden));
    check(folded == 5, "and peer talk folded, the tool's line in it too: " + std::to_string(folded));
    // What v1 held for alder: its entry stands where v1 shows it, and it still waits to be given.
    check(sync::read_session_transcript(eng.store(), 1, open_turn, got), "alder's conversation is given too");
    std::size_t held = 0;
    for (const auto& e : got) held += e.text == mig::testing::fixture_held_entry().text;
    std::size_t waits = 0;
    for (const auto& m : eng.bus().snapshot().messages) waits += m.id == mig::testing::kHeldMessageId;
    check(held == 1 && waits == 1, "the message v1 held is shown once, and waits in the bus");
    eng.close();
}

}  // namespace

int main() {
    std::string base = (fs::current_path() / "engine-import-native-XXXXXX").string();
    if (::mkdtemp(base.data()) == nullptr) {
        std::fprintf(stderr, "mkdtemp failed\n");
        return 1;
    }
    char resolved[PATH_MAX];
    if (::realpath(base.c_str(), resolved) != nullptr) base = resolved;
    const std::string v1 = base + "/v1", to = base + "/v2";
    mig::testing::make_v1_with_sessions(v1);
    const std::string v1_id = mig::v1_server_id(mig::testing::kFixtureEpoch);

    mig::ImportOptions o;
    o.from = v1;
    o.to = to;
    mig::ImportReport rep;
    const auto imported = mig::run_import(o, rep);
    check(imported.ok(), "the import succeeds: " + imported.message);

    std::string first_id;
    {
        nexus::app::bus::ManualClock clock(mig::testing::kT0 + 60'000);  // no real time in a unit test
        nexus::app::engine::EngineConfig cfg;
        std::ofstream(to + "/" + nexus::app::engine::kImportGoFile).flush();  // the person's word: the AIs may start
        cfg.state_dir = to;
        cfg.clock_override = &clock;
        nexus::app::engine::UnifiedServerEngine eng(cfg);
        const auto st = eng.open(false);
        check(st.ok(), "the engine opens the import: " + st.what);
        if (st.ok()) {
            first_id = eng.server_guid();
            check(!first_id.empty() && first_id != v1_id, "the engine minted its own server id");

            const auto ids = eng.drivers().session_ids();
            check(ids.size() == 3, "the driver manager holds the three sessions (" + std::to_string(ids.size()) + ")");
            const auto* a = eng.drivers().session("1");
            check(a != nullptr && a->transcript.size() == 6, "alder's session has its six entries");
            if (a != nullptr && a->transcript.size() == 6) {
                check(a->transcript[0].at_ms == mig::testing::kT0 + 1000 &&
                          a->transcript[5].at_ms == mig::testing::kT0 + 5000,
                      "each entry has its time");
                check(a->transcript[4].peer, "birch's message is peer talk");
                check(a->global_id == first_id + ".1", "the session is stamped with the engine's id");
            }
            const auto* b = eng.drivers().session("2");
            check(b != nullptr && b->transcript.size() == 2, "birch's session has its two entries");
            check(eng.drivers().session("3") != nullptr, "the archived session is there to load");

            const auto bs = eng.bus().snapshot();
            check(bs.sessions.size() == 3, "the bus has the three sessions and opened none for the roster (" +
                                               std::to_string(bs.sessions.size()) + ")");
            bool pred = false;
            for (const auto& p : bs.predecessors) pred = pred || (p.guid == v1_id && p.next_session == 4);
            check(pred, "v1's server id is the predecessor");

            nexus::app::bus::SendRequest req;
            req.from_session = 2;
            req.to = v1_id + ".1";
            req.subject = "Paint";
            req.body = "The paint is in the shed.";
            const auto sent = eng.bus().send(req);
            check(sent.status.ok && sent.target_session == 1,
                  "a message to v1's identity of session 1 reaches it: " + sent.status.message);

            // A reply to the message v1 gave alder resolves to it: back to birch's session 2.
            nexus::app::bus::SendRequest reply;
            reply.from_session = 1;
            reply.to = "birch";
            reply.reply_to = mig::testing::kBirchMessageId;
            reply.subject = "Re: The fence";
            reply.body = "Painted.";
            const auto replied = eng.bus().send(reply);
            check(replied.status.ok && replied.target_session == 2,
                  "a reply to v1's message reaches its sender's session: " + replied.status.message);

            // The board's notes and their files read as the board reads them.
            nexus::app::broker::BusBoardHost board(eng.bus(), eng.store());
            std::string bytes, why;
            check(board.file(mig::testing::kSharedNoteId, "seeds.txt", bytes, why) && bytes == mig::testing::kSeedsFile,
                  "the shared note's file reads whole through the board: " + why);
            std::vector<nexus::app::broker::BoardNoteInfo> notes;
            check(board.visible("alder", notes, why) && !notes.empty(), "alder's board lists the imported notes");

            // alder's timer comes due; v1, which may still be running, sends it: v2 does not.
            clock.set(mig::testing::kT0 + 2 * mig::testing::kHourMs);
            (void)eng.tick_bus();
            bool any_timer = false;
            for (const auto& m : eng.bus().snapshot().messages) any_timer = any_timer || m.from_timer;
            check(!any_timer, "no imported timer fires in v2 while v1 may still run it");
            check(eng.bus().snapshot().wakes.empty(), "no imported wake is in the live bus");
            const auto* alder = eng.drivers().session("1");
            check(alder != nullptr && alder->queue.empty(), "v1's queued prompt is not in the v2 driver's queue");

            const auto rec = nexus::app::drivers::whole_session_record(eng.store(), "1");
            check(rec.has_value(), "the session's record is in the store");
            nexus::app::drivers::SessionSnapshot stored;
            check(rec && nexus::app::drivers::decode_session_record(nexus::app::store::ByteSpan(rec->value), stored).is_ok() &&
                      stored.transcript.size() >= 6 && stored.transcript[3].at_ms == mig::testing::kT0 + 3000,
                  "the record the engine keeps still holds the entries' times");
        }
        eng.close();
    }
    {
        nexus::app::bus::ManualClock clock(mig::testing::kT0 + 120'000);
        nexus::app::engine::EngineConfig cfg;
        cfg.state_dir = to;
        cfg.clock_override = &clock;
        nexus::app::engine::UnifiedServerEngine eng(cfg);
        const auto st = eng.open(false);
        check(st.ok(), "the engine opens it again: " + st.what);
        if (st.ok()) check(eng.server_guid() == first_id, "and keeps the server id it minted");
        eng.close();
    }

    given_to_a_window(base);

    std::error_code ec;
    fs::remove_all(base, ec);
    if (failures != 0) {
        std::fprintf(stderr, "app_engine_import_native_test: %d check(s) failed\n", failures);
        return 1;
    }
    std::printf("app_engine_import_native_test: all checks passed\n");
    return 0;
}

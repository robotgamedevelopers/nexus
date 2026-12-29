// Row 5.3: once v1 is stopped, the importer's gate (app/migration/importer_gate.h) releases what the import held back,
// and the engine opens the release and runs it as its own.
//
// - a made-up v1 (app/migration/tests/importer_v1_fixture.h make_v1_for_gate) imports, and is released at a time
//   given as an argument; the engine then opens the state directory (the clock is an argument: ManualClock)
// - the mail v1 held for alder is in the bus, not said to be delivered; both wakes are in the live bus
// - birch's open v1 turn is cut by the release, as v2's restart cuts one (RETURNED owed) and its owed prompts are queued
// - with alder's driver started (a made-up driver program that answers each turn), the person's queued prompt opens its
//   turn with its one entry; then the bus gives the held mail, which is Delivered and has exactly one entry
// - owed work starts by itself after a release as after a restart (app_drivers_owed_work); alder's first start is the
//   test's own, once its session has the made-up driver program
// - the released timer does not fire before its time and fires at it (tick_bus), to alder's session 1
//
// The driver program is a shell script run as alder's (the admin seat's) driver: a functional test.
#include "app/engine/import_hold.h"
#include "app/engine/engine.h"
#include "app/bus/traits.h"
#include "app/drivers/sessions.h"
#include "app/migration/importer.h"
#include "app/migration/importer_gate.h"
#include "app/migration/importer_v1_state.h"
#include "app/migration/tests/importer_v1_fixture.h"
#include "app/store/store.h"
#include "app/store/fs.h"
#include "app/sync/sync.h"
#include "app/sync/transcript_log.h"
#include "app/tests/claude_token_fixture.h"

#include <algorithm>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <memory>
#include <map>
#include <set>
#include <string>
#include <vector>

#include <limits.h>
#include <stdlib.h>
#include <sys/stat.h>
#include <unistd.h>

namespace fs = std::filesystem;
namespace mig = nexus::app::migration;
namespace drivers = nexus::app::drivers;

namespace {

int failures = 0;

void check(bool cond, const std::string& what) {
    if (!cond) {
        std::fprintf(stderr, "CHECK failed: %s\n", what.c_str());
        ++failures;
    }
}

std::size_t items_with(const drivers::SessionSnapshot& s, const std::string& text) {
    return static_cast<std::size_t>(std::count_if(s.transcript.begin(), s.transcript.end(),
                                                  [&](const auto& it) { return it.text == text; }));
}

}  // namespace

int main() {
    std::string base = (fs::current_path() / "engine-import-release-XXXXXX").string();
    if (::mkdtemp(base.data()) == nullptr) {
        std::fprintf(stderr, "mkdtemp failed\n");
        return 1;
    }
    char resolved[PATH_MAX];
    if (::realpath(base.c_str(), resolved) != nullptr) base = resolved;
    const std::string v1 = base + "/v1", to = base + "/v2";
    mig::testing::make_v1_for_gate(v1);
    const std::uint64_t t0 = mig::testing::kT0;

    {
        mig::ImportOptions o;
        o.from = v1;
        o.home_dir = v1 + "-home";
        std::filesystem::create_directories(o.home_dir);
        o.to = to;
        mig::ImportReport rep;
        const auto imported = mig::run_import(o, rep);
        check(imported.ok(), "the import succeeds: " + imported.message);
        mig::GateOptions g;
        g.from = v1;
        g.to = to;
        mig::GateReport gate_rep;
        const auto released = mig::release_v1_gate(g, gate_rep);
        check(released.ok(), "the release succeeds: " + released.message);
        check(gate_rep.wakes == 2 && gate_rep.held_messages == 1 && gate_rep.open_turns == 1,
              "and releases what was held back");
    }

    {
        // v2's first open writes no session's record again for what the import left out: of a store of a real size each such
        // write is a compaction of the whole of it, and core waits two seconds for the server's hello. (This v1 names no
        // program for its drivers. With one, the engine gives each AI's sessions their launch settings at its first open,
        // engine.cpp provision_primary_drivers: they depend on where v2 runs, and are its own to write.)
        const auto records = [&] {
            const auto os = nexus::app::store::make_os_fs();
            std::unique_ptr<nexus::app::store::Store> store;
            nexus::app::store::OpenOptions opts;
            opts.create_if_missing = false;
            opts.read_only = true;
            std::map<std::string, std::uint64_t> versions;
            if (nexus::app::store::Store::open(*os, to + "/store", opts, store).is_ok()) {
                for (const auto& r : store->list(std::string(drivers::DriverSessionManager::kSessionKind))) versions[r.key] = r.version;
            }
            return versions;
        };
        const auto before = records();
        nexus::app::bus::ManualClock first_clock(t0 + 60'000);
        nexus::app::engine::EngineConfig first;
        std::ofstream(to + "/" + nexus::app::engine::kImportGoFile).flush();  // the person's word: the AIs may start
        first.state_dir = to;
        first.clock_override = &first_clock;
        const auto open_once = [&] {
            nexus::app::engine::UnifiedServerEngine eng(first);
            const auto opened = eng.open(false);
            check(opened.ok(), "the engine opens the release: " + opened.what);
            eng.close();
        };
        open_once();
        const auto after = records();
        std::set<std::uint64_t> commits;  // the versions the first open wrote: each tab's launch settings, all in one commit
        for (const auto& [id, version] : after) {
            const auto was = before.find(id);
            if (was == before.end() || was->second != version) commits.insert(version);
        }
        check(before.size() == 3 && after.size() == 3 && commits.size() <= 1,
              "and writes the sessions' launch settings in one commit at most (" + std::to_string(commits.size()) + ")");
        open_once();
        check(records() == after, "and the next open leaves every session's record as it is");
    }

    const std::string held_text = mig::testing::fixture_held_entry().text;
    const std::string held_prompt = mig::testing::fixture_held_entry().bus_prompt;
    const fs::path child = fs::path(base) / "release-driver";
    {
        std::ofstream script(child);
        script << R"SH(#!/bin/sh
while IFS= read -r line; do
    case "$line" in
        *'"kind":"send"'*)
            turn=$(printf '%s\n' "$line" | sed -n 's/.*"turn":\([0-9][0-9]*\).*/\1/p')
            printf '{"kind":"text","turn":%s,"delta":"reply %s"}\n' "$turn" "$turn"
            printf '{"kind":"done","turn":%s,"outcome":"ok"}\n' "$turn"
            ;;
    esac
done
)SH";
    }
    check(::chmod(child.c_str(), 0700) == 0, "the driver program is made");

    // Its accounts are signed in: a message for an AI whose account is signed out is held (the sign-in itself is
    // engine_sign_in_test's).
    nexus::app::test::store_claude_fixture_tokens(fs::path(to) / "nexus-config");
    nexus::app::bus::ManualClock clock(t0 + 90'000);  // no real time: the clock is an argument
    nexus::app::engine::EngineConfig cfg;
    cfg.state_dir = to;
    cfg.allow_window_prompt = [](const std::string&, const std::string&) { return true; };
    cfg.clock_override = &clock;
    nexus::app::engine::UnifiedServerEngine eng(cfg);
    const auto st = eng.open(false);
    check(st.ok(), "the engine opens the release: " + st.what);
    if (st.ok()) {
        const auto bs = eng.bus().snapshot();
        bool held_queued = false;
        for (const auto& m : bs.messages) {
            held_queued = held_queued || (m.id == mig::testing::kHeldMessageId && m.delivered_at_ms == 0 &&
                                          m.stage != nexus::app::bus::MessageStage::Delivered);
        }
        check(held_queued, "the mail v1 held is in the bus, not said to be delivered");
        check(bs.wakes.size() == 2, "both wakes are in the live bus (" + std::to_string(bs.wakes.size()) + ")");

        const auto* birch = eng.drivers().session("2");
        check(birch != nullptr && birch->open_turn == 0 && birch->return_owed >= 1,
              "birch's open v1 turn is cut, RETURNED owed");
        check(birch != nullptr && birch->queue.size() == 5 && birch->queue.front().is_wake,
              "birch is told to go on with the cut turn, ahead of its four owed prompts");

        const auto* alder = eng.drivers().session("1");
        check(alder != nullptr && alder->queue.size() == 1 && alder->queue[0].text == "And the gate?",
              "alder's queue is the person's prompt");
        check(alder != nullptr && items_with(*alder, held_text) == 1 && items_with(*alder, held_prompt) == 0,
              "the held message has its entry before it is given, as in v1");

        // No released timer before its time.
        (void)eng.tick_bus();
        (void)eng.tick_bus();  // the first look settles what the old drivers had, the second starts what is owed
        bool timer = false;
        for (const auto& m : eng.bus().snapshot().messages) timer = timer || m.from_timer;
        check(!timer, "no timer fires before its time");

        // alder's driver starts and the queue drains: the person's prompt, then the held mail.
        if (alder != nullptr) {
            drivers::SessionConfig dc = alder->config;
            dc.harness = drivers::Harness::Mock;
            dc.binary = child.string();
            dc.project_dir = base;
            check(eng.drivers().create_or_update_session(dc).is_ok(), "alder's session takes the driver program");
            const auto started = eng.drivers().admin_start("1", true, clock.now_ms());
            check(started.is_ok() && !alder->sign_in_held, "alder's driver starts: " + started.message());
            const std::uint64_t first = alder->open_turn;
            check(first != 0 && items_with(*alder, "And the gate?") == 1,
                  "the person's queued prompt opens its turn with its entry");
            // Each poll waits at most 50 ms for the driver's lines; 100 of them bound the wait.
            for (int i = 0; i < 100 && alder->open_turn != 0; ++i) {
                if (!eng.drivers().poll_session("1", 50, clock.now_ms()).is_ok()) break;
            }
            check(alder->open_turn == 0 && alder->queue.empty(), "the person's turn ran and ended");
            // Then the bus gives the held mail, as any other: each pass gives what can go and reads the driver.
            const auto held_stage = [&]() {
                for (const auto& m : eng.bus().snapshot().messages) {
                    if (m.id == mig::testing::kHeldMessageId) return m.stage;
                }
                return nexus::app::bus::MessageStage::Refused;
            };
            for (int i = 0; i < 100 && (alder->next_turn < first + 2 || alder->open_turn != 0); ++i) {
                (void)eng.tick_bus();
                (void)eng.bus().dispatch_all();
                if (!eng.drivers().poll_session("1", 50, clock.now_ms()).is_ok()) break;
            }
            check(held_stage() == nexus::app::bus::MessageStage::Delivered, "the held mail is Delivered once given");
            check(items_with(*alder, "reply " + std::to_string(first + 1)) == 1, "the held mail's turn was answered");
            const auto entries = std::count_if(alder->transcript.begin(), alder->transcript.end(), [&](const auto& it) {
                return it.text.find(mig::testing::kHeldMessageId) != std::string::npos || it.text == held_text;
            });
            check(entries == 1, "and the transcript holds exactly one entry for it (" + std::to_string(entries) + ")");
            std::uint64_t open_turn = 0;
            std::vector<nexus::app::sync::SyncedTranscriptEntry> given;
            check(nexus::app::sync::read_session_transcript(eng.store(), 1, open_turn, given) &&
                      std::count_if(given.begin(), given.end(), [&](const auto& e) { return e.text == held_text; }) == 1,
                  "and a window is given it once");
        }

        // The released timer fires at its time, to alder's session 1.
        clock.set(t0 + 2 * mig::testing::kHourMs);
        (void)eng.tick_bus();
        bool fired = false;
        for (const auto& m : eng.bus().snapshot().messages) fired = fired || (m.from_timer && m.to_session == 1);
        check(fired, "the released timer fires at its time, to session 1");
        std::size_t held_copies = 0;
        for (const auto& m : eng.bus().snapshot().messages) held_copies += m.id == mig::testing::kHeldMessageId;
        check(held_copies == 1, "the held message is one message");
    }
    eng.close();

    std::error_code ec;
    fs::remove_all(base, ec);
    if (failures != 0) {
        std::fprintf(stderr, "app_engine_import_release_test: %d check(s) failed\n", failures);
        return 1;
    }
    std::printf("app_engine_import_release_test: all checks passed\n");
    return 0;
}

// The hold an import puts on v2 (import_hold.h), through the engine on a released import that has everything that starts an
// AI by itself: a person's queued prompt, a turn v1's stop cut, mail v1 held, and a timer whose time comes.
//
// - opened, looked at again and again while its clock goes on for days, and opened again: no driver starts, no message is
//   given, no timer fires, no session's record changes; a start that is asked for is refused, and says why
// - with the person's word, at a look or at an open: each goes, once; the word is taken once, and the next open is not held
// - an AI the person had stopped in v1 is stopped still
//
// The driver program is a shell script: a functional test. The clock is an argument.
#include "app/bus/types.h"
#include "app/engine/engine.h"
#include "app/sync/picker_info.h"
#include "app/engine/import_hold.h"
#include "app/engine/roster_settings.h"
#include "app/migration/importer.h"
#include "app/migration/importer_gate.h"
#include "app/migration/tests/importer_v1_fixture.h"

#include <algorithm>
#include <chrono>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <map>
#include <memory>
#include <string>
#include <thread>

#include <limits.h>
#include <stdlib.h>
#include <sys/stat.h>
#include <unistd.h>

namespace {

namespace fs = std::filesystem;
namespace mig = nexus::app::migration;
namespace ae = nexus::app::engine;
namespace drivers = nexus::app::drivers;
namespace store = nexus::app::store;

int failures = 0;
void check(bool cond, const std::string& what) {
    if (!cond) {
        std::fprintf(stderr, "CHECK failed: %s\n", what.c_str());
        ++failures;
    }
}

struct Seen {
    std::map<std::string, std::uint64_t> versions;  // each session's record
    std::size_t started = 0;                        // the program's own count of its runs
    std::size_t given = 0, timers = 0;
};

Seen look(ae::UnifiedServerEngine& eng, const fs::path& runs) {
    Seen out;
    for (const auto& r : eng.store().list(std::string(drivers::DriverSessionManager::kSessionKind))) out.versions[r.key] = r.version;
    std::ifstream in(runs);
    for (std::string line; std::getline(in, line);) ++out.started;
    for (const auto& m : eng.bus().snapshot().messages) {
        out.given += m.id == mig::testing::kHeldMessageId && m.stage == nexus::app::bus::MessageStage::Delivered;
        out.timers += m.from_timer ? 1 : 0;
    }
    return out;
}

std::size_t shown(const drivers::SessionSnapshot& s, const std::string& text) {
    return static_cast<std::size_t>(std::count_if(s.transcript.begin(), s.transcript.end(),
                                                  [&](const auto& it) { return it.text.find(text) != std::string::npos; }));
}

// `at_open`: the word is there when the server opens, not while it runs.
void run(const std::string& base, bool at_open) {
    const std::string v1 = base + "/v1", to = base + "/v2";
    auto from = mig::testing::fixture_store_for_gate();
    from.raw_applied["nexus:stopped:birch"] = 1;  // the person's stop, made in v1
    mig::testing::make_v1_from(v1, from);
    const std::string birch_home = base + "/birch-home";
    fs::create_directories(birch_home);
    {
        std::string ais = mig::testing::fixture_ais();
        char host[256] = {};
        (void)::gethostname(host, sizeof host - 1);
        const std::string name = "\"name\":\"birch\",";
        const auto at = ais.find(name);
        check(at != std::string::npos, "the fixture's roster has birch");
        if (at != std::string::npos) {
            ais.insert(at + name.size(), "\"instances\":[{\"name\":\"main\",\"machine\":\"" + ae::server_machine("", host) +
                                             "\",\"dir\":\"" + birch_home + "\"}],");
        }
        mig::testing::fixture_put(v1 + "/nexus-config/ais.json", ais);
        mig::testing::fixture_put(v1 + "/ais/birch/memory/MEMORY.md", "The shed key is under the pot.\n");
    }
    const fs::path runs = fs::path(base) / "runs", child = fs::path(base) / "driver";
    {
        std::ofstream script(child);
        script << "#!/bin/sh\necho run >> '" << runs.string() << "'\n" << R"SH(
while IFS= read -r line; do
    case "$line" in
        *'"kind":"send"'*)
            turn=$(printf '%s\n' "$line" | sed -n 's/.*"turn":\([0-9][0-9]*\).*/\1/p')
            printf '{"kind":"done","turn":%s,"outcome":"ok"}\n' "$turn"
            ;;
    esac
done
)SH";
    }
    check(::chmod(child.c_str(), 0700) == 0, "the driver program is made");
    {
        mig::ImportOptions o;
        o.from = v1;
        o.home_dir = v1 + "-home";
        fs::create_directories(o.home_dir);
        o.to = to;
        mig::ImportReport rep;
        const auto imported = mig::run_import(o, rep);
        check(imported.ok(), "the import succeeds: " + imported.message);
        mig::GateOptions g;
        g.from = v1;
        g.to = to;
        mig::GateReport gate;
        const auto released = mig::release_v1_gate(g, gate);
        check(released.ok(), "the release succeeds: " + released.message);
        if (!released.ok()) return;
    }
    nexus::app::bus::ManualClock clock(mig::testing::kT0 + 90'000);
    ae::EngineConfig cfg;
    cfg.state_dir = to;
    cfg.clock_override = &clock;
    cfg.allow_window_prompt = [](const std::string&, const std::string&) { return true; };
    const auto opened = [&](const char* when) {
        auto eng = std::make_unique<ae::UnifiedServerEngine>(cfg);
        const auto st = eng->open(false);
        check(st.ok(), std::string("the engine opens ") + when + ": " + st.what);
        return eng;
    };
    auto eng = opened("the release");
    check(eng->import_held(), "it is held");
    check(fs::exists(to + "/ais/birch/memory/MEMORY.md") && !fs::exists(birch_home + "/working-memory"), "an imported memory stays where it is");
    for (const char* id : {"1", "2"}) {
        drivers::SessionConfig dc = eng->drivers().session(id)->config;
        dc.harness = drivers::Harness::Mock;
        dc.binary = child.string();
        dc.project_dir = base;
        check(eng->drivers().create_or_update_session(dc).is_ok(), "its sessions have a program that would run");
    }
    const Seen before = look(*eng, runs);
    for (int days = 0; days < 3; ++days) {
        for (int i = 0; i < 20; ++i) {
            clock.set(clock.now_ms() + 72 * 60'000);
            (void)eng->tick_bus();
        }
        eng.reset();
        eng = opened("again");
        check(eng->import_held(), "it is held after a restart");
    }
    const Seen held = look(*eng, runs);
    check(held.started == 0, "no driver was started (" + std::to_string(held.started) + ")");
    check(held.given == 0 && held.timers == 0, "no mail was given and no timer fired");
    nexus::app::sync::ArchivedSessionRecord archived;
    const auto listed = eng->store().get(nexus::app::sync::kKindArchivedSession, "3");
    check(listed && nexus::app::sync::decode_archived_session_record(listed->value, archived) && archived.name == "old-work",
          "/load lists the archived session");
    check(before.versions == held.versions, "no session changed");
    const auto asked = eng->drivers().admin_start("1", true, clock.now_ms());
    check(!asked.is_ok() && asked.message().find("waits for its person's word") != std::string::npos,
          "a start that is asked for is refused, and says why: " + asked.message());
    check(!eng->drivers().session("1")->queue.empty() && shown(*eng->drivers().session("1"), "And the gate?") == 0,
          "the person's prompt waits");

    if (at_open) eng.reset();
    std::ofstream(to + "/" + ae::kImportGoFile).flush();
    if (at_open) {
        eng = opened("with the word");
    } else {
        (void)eng->tick_bus();
    }
    check(!eng->import_held() && !fs::exists(to + "/" + ae::kImportGoFile), "the word ends it, and is taken");
    check(!eng->store().get(ae::kImportHoldKind, ae::kImportHoldKey), "for good");
    for (int i = 0; i < 400; ++i) {
        (void)eng->tick_bus();
        const auto* alder = eng->drivers().session("1");
        const Seen now = look(*eng, runs);
        if (alder->queue.empty() && alder->open_turn == 0 && now.given == 1 && now.timers != 0 && shown(*alder, "And the gate?") == 1) break;
        std::this_thread::sleep_for(std::chrono::milliseconds(10));  // the program is a process: its lines come when they come
    }
    const Seen after = look(*eng, runs);
    const auto& alder = *eng->drivers().session("1");
    check(after.started == 1, "alder's driver was started once, and birch's, stopped, not (" + std::to_string(after.started) + ")");
    check(alder.queue.empty() && shown(alder, "And the gate?") == 1, "the person's prompt went, once");
    check(after.given == 1, "the mail v1 held was given");
    check(after.timers >= 1, "the timer fired");
    check(eng->drivers().session("2")->stopped_by_person && !eng->drivers().session("2")->queue.empty(), "birch is stopped still");
    eng.reset();
    eng = opened("after it");
    check(!eng->import_held(), "and no later open is held");
    check(fs::exists(birch_home + "/working-memory/MEMORY.md"), "and the memory is in its AI's home");
    eng->close();
}

// An import with no conversation, whose timer is due: held as well. And no word ends the hold of one that is not released.
void without_conversations(const std::string& base) {
    const std::string v1 = base + "/v1", to = base + "/v2";
    mig::testing::make_v1_from(v1, mig::V1StoreState{});
    fs::remove(v1 + "/store/log");
    mig::testing::fixture_put(v1 + "/store/log", "");
    mig::ImportOptions o;
    o.from = v1;
    o.home_dir = v1 + "-home";
    fs::create_directories(o.home_dir);
    o.to = to;
    mig::ImportReport rep;
    const auto imported = mig::run_import(o, rep);
    check(imported.ok(), "an import with no conversation succeeds: " + imported.message);
    nexus::app::bus::ManualClock clock(mig::testing::kT0 + 72 * mig::testing::kHourMs);
    ae::EngineConfig cfg;
    cfg.state_dir = to;
    cfg.clock_override = &clock;
    std::ofstream(to + "/" + ae::kImportGoFile).flush();
    {
        ae::UnifiedServerEngine eng(cfg);
        const auto st = eng.open(false);
        check(st.ok() && eng.import_held(), "it is held, though the word is there: it is not released: " + st.what);
        (void)eng.tick_bus();
        check(eng.import_held() && fs::exists(to + "/" + ae::kImportGoFile), "and stays so");
        eng.close();
    }
    mig::GateOptions g;
    g.from = v1;
    g.to = to;
    mig::GateReport gate;
    const auto released = mig::release_v1_gate(g, gate);
    check(released.ok() && gate.wakes != 0, "it is released: " + released.message);
    ae::UnifiedServerEngine eng(cfg);
    check(eng.open(false).ok() && !eng.import_held(), "and the word that waited ends the hold");
    eng.close();
}

}  // namespace

int main() {
    std::string base = (fs::current_path() / "engine-import-hold-XXXXXX").string();
    if (::mkdtemp(base.data()) == nullptr) return 1;
    char resolved[PATH_MAX];
    if (::realpath(base.c_str(), resolved) != nullptr) base = resolved;
    fs::create_directories(base + "/a");
    fs::create_directories(base + "/b");
    run(base + "/a", false);
    run(base + "/b", true);
    fs::create_directories(base + "/c");
    without_conversations(base + "/c");
    std::error_code ec;
    fs::remove_all(base, ec);
    if (failures != 0) return 1;
    std::printf("engine_import_hold_test: all checks passed\n");
    return 0;
}

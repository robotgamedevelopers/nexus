// Row 5.3: an AI that was off duty in v1 is not given its mail by the import's release, nor by the engine that opens it,
// until it is back on duty.
//
// - a made-up v1 (app/migration/tests/importer_v1_fixture.h make_v1_whole: alder off duty, with mail v1 held for it and a
//   notice of ended work v1 owes it) imports and is released; its credits book is left out, for an account out of credits
//   would hold the mail as well
// - the engine opens it: alder's presence, ledger and note are v1's
// - with alder's driver running and idle, no pass of the bus gives it anything, and the held mail says why
// - alder goes on duty: the held mail and the notice are both given, once each
//
// The driver program is a shell script run as alder's (the admin seat's) driver: a functional test. The clock is an
// argument.
#include "app/engine/engine.h"
#include "app/bus/traits.h"
#include "app/drivers/sessions.h"
#include "app/migration/importer.h"
#include "app/migration/importer_gate.h"
#include "app/migration/tests/importer_v1_fixture.h"

#include <cstdio>
#include <filesystem>
#include <fstream>
#include <string>

#include <limits.h>
#include <stdlib.h>
#include <sys/stat.h>
#include <unistd.h>

namespace fs = std::filesystem;
namespace mig = nexus::app::migration;
namespace bus = nexus::app::bus;
namespace drivers = nexus::app::drivers;

namespace {

int failures = 0;

void check(bool cond, const std::string& what) {
    if (!cond) {
        std::fprintf(stderr, "CHECK failed: %s\n", what.c_str());
        ++failures;
    }
}

}  // namespace

int main() {
    std::string base = (fs::current_path() / "engine-import-duty-XXXXXX").string();
    if (::mkdtemp(base.data()) == nullptr) {
        std::fprintf(stderr, "mkdtemp failed\n");
        return 1;
    }
    char resolved[PATH_MAX];
    if (::realpath(base.c_str(), resolved) != nullptr) base = resolved;
    const std::string v1 = base + "/v1", to = base + "/v2";
    mig::testing::make_v1_whole(v1);
    fs::remove(v1 + "/credits");
    {
        mig::ImportOptions o;
        o.from = v1;
        o.to = to;
        mig::ImportReport rep;
        const auto imported = mig::run_import(o, rep);
        check(imported.ok(), "the import succeeds: " + imported.message);
        mig::GateOptions g;
        g.from = v1;
        g.to = to;
        mig::GateReport released;
        const auto done = mig::release_v1_gate(g, released);
        check(done.ok(), "the release succeeds: " + done.message);
    }
    const fs::path child = fs::path(base) / "duty-driver";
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

    bus::ManualClock clock(mig::testing::kT0 + 90'000);
    nexus::app::engine::EngineConfig cfg;
    cfg.state_dir = to;
    cfg.clock_override = &clock;
    nexus::app::engine::UnifiedServerEngine eng(cfg);
    const auto st = eng.open(false);
    check(st.ok(), "the engine opens the release: " + st.what);
    if (st.ok()) {
        const bus::Presence p = eng.bus().presence("alder");
        check(p.duty == bus::Duty::Off && p.note == mig::testing::kFixtureDutyNote &&
                  p.until_ms == mig::testing::kT0 + 5 * mig::testing::kHourMs,
              "alder is off duty, until when and with the note it gave v1");
        check(eng.broker().directory().server_dir == to, "the grants are this directory's own, v1 being stopped");
        check(eng.owned_ledger().list("alder").size() == 2 && eng.owned_ledger().list("birch").size() == 1,
              "the ledger lists what each declared");

        // What alder's session has been given or not: the held message and the notice of ended work.
        const auto count = [&](bus::MessageStage stage) {
            int n = 0;
            for (const auto& m : eng.bus().snapshot().messages) {
                if (m.to_session != 1 || m.stage != stage) continue;
                n += m.id == mig::testing::kHeldMessageId || m.from_ai == "nexus" ? 1 : 0;
            }
            return n;
        };
        const auto* alder = eng.drivers().session("1");
        check(alder != nullptr, "alder's session is there");
        if (alder != nullptr) {
            drivers::SessionConfig dc = alder->config;
            dc.harness = drivers::Harness::Mock;
            dc.binary = child.string();
            dc.project_dir = base;
            check(eng.drivers().create_or_update_session(dc).is_ok(), "alder's session takes the driver program");
            const auto started = eng.drivers().admin_start("1", true, clock.now_ms());
            check(started.is_ok(), "alder's driver starts: " + started.message());
            // Each poll waits at most 50 ms for the driver's lines; the counts bound every wait.
            for (int i = 0; i < 100 && alder->open_turn != 0; ++i) {
                if (!eng.drivers().poll_session("1", 50, clock.now_ms()).is_ok()) break;
            }
            check(alder->open_turn == 0 && alder->queue.empty(), "the person's queued prompt is answered, duty or not");
            const auto turns = alder->next_turn;
            for (int i = 0; i < 5; ++i) {
                (void)eng.tick_bus();
                (void)eng.bus().dispatch_all();
                (void)eng.drivers().poll_session("1", 10, clock.now_ms());
            }
            check(alder->next_turn == turns && alder->open_turn == 0, "off duty, no turn is opened for its mail");
            check(count(bus::MessageStage::Delivered) == 0 &&
                      count(bus::MessageStage::Queued) + count(bus::MessageStage::Held) == 2,
                  "and neither message is given");

            const auto back = eng.bus().set_duty("alder", bus::Duty::On);
            check(back.ok, "alder comes back on duty: " + back.message);
            for (int i = 0; i < 200 && (count(bus::MessageStage::Delivered) < 2 || alder->open_turn != 0); ++i) {
                (void)eng.tick_bus();
                (void)eng.bus().dispatch_all();
                if (!eng.drivers().poll_session("1", 50, clock.now_ms()).is_ok()) break;
            }
            check(count(bus::MessageStage::Delivered) == 2, "then both are given (" +
                                                                std::to_string(count(bus::MessageStage::Delivered)) + ")");
            int notices = 0;
            for (const auto& it : alder->transcript) {
                notices += it.text.find("notice ended-work-2, ") != std::string::npos ? 1 : 0;
            }
            check(notices == 1, "and alder reads the notice of ended work once (" + std::to_string(notices) + ")");
        }
    }
    eng.close();

    std::error_code ec;
    fs::remove_all(base, ec);
    if (failures != 0) {
        std::fprintf(stderr, "app_engine_import_duty_test: %d check(s) failed\n", failures);
        return 1;
    }
    std::printf("app_engine_import_duty_test: all checks passed\n");
    return 0;
}

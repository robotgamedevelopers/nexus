// Row 5.3: once v1 is stopped, the importer's gate (app/migration/importer_gate.h) releases what the import held back,
// and the engine opens the release and runs it as its own.
//
// - a made-up v1 (app/migration/tests/importer_v1_fixture.h make_v1_for_gate) imports, and is released at a time
//   given as an argument; the engine then opens the state directory (the clock is an argument: ManualClock)
// - the mail v1 held for alder is in the bus, not said to be delivered; both wakes are in the live bus
// - birch's open v1 turn is cut by the engine's restart recovery (RETURNED owed) and its owed prompts are queued
// - with alder's driver started (a made-up driver program that answers each turn), the person's queued prompt opens its
//   turn with its one entry; then the bus gives the held mail, which is Delivered and has exactly one entry
// - nothing in v2 starts a driver for owed work yet, after a release as after a restart (gate 3's rows): the test does
// - the released timer does not fire before its time and fires at it (tick_bus), to alder's session 1
//
// The driver program is a shell script run as alder's (the admin seat's) driver: a functional test.
#include "app/engine/engine.h"
#include "app/bus/traits.h"
#include "app/drivers/sessions.h"
#include "app/migration/importer.h"
#include "app/migration/importer_gate.h"
#include "app/migration/importer_v1_state.h"
#include "app/migration/tests/importer_v1_fixture.h"

#include <algorithm>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <map>
#include <string>
#include <fcntl.h>
#include <sys/file.h>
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

// Row 6.3, offline only. The fixture's store lock stands in for a running v1.
// Compare every directory, link target and regular file before handing it back.
using Tree = std::map<std::string, std::string>;
Tree snapshot(const std::string& root) {
    Tree tree;
    for (const auto& entry : fs::recursive_directory_iterator(root)) {
        const auto& path = entry.path();
        if (entry.is_symlink()) {
            tree[path.string()] = "link " + fs::read_symlink(path).string();
        } else if (entry.is_directory()) {
            tree[path.string()] = "directory";
        } else {
            std::ifstream file(path, std::ios::binary);
            check(file.good(), "open " + path.string());
            tree[path.string()] = "file " + std::string(std::istreambuf_iterator<char>(file), {});
            check(!file.bad(), "read " + path.string());
        }
    }
    return tree;
}

int take_lock(const std::string& v1) {
    const int fd = ::open((v1 + "/store").c_str(), O_RDONLY | O_DIRECTORY);
    if (fd >= 0 && ::flock(fd, LOCK_EX | LOCK_NB) == 0) return fd;
    if (fd >= 0) ::close(fd);
    check(false, "v1 can take its store lock");
    return -1;
}

// Opt in with --rehearsal-size. Session 30 carries one 60 MB conversation.
void large_fixture(const std::string& v1) {
    namespace fx = mig::testing;
    auto st = fx::fixture_store_for_gate();
    st.next_session = 31;
    for (unsigned id = 4; id <= 30; ++id) {
        auto& s = st.sessions[id];
        s.id = id;
        s.info = st.sessions.at(3).info;
        s.info.name = "garden-" + std::to_string(id);
    }
    for (unsigned i = 0; i < 600; ++i) {
        auto text = std::to_string(i) + " garden notes ";
        text.resize(100000, static_cast<char>('a' + i % 26));
        st.sessions.at(30).transcript.push_back(fx::fixture_entry(i % 2, text, fx::kT0 + i));
    }
    // Three messages are already in the fixture.
    for (unsigned i = 0; i < 2997; ++i) {
        const auto n = std::to_string(10000 + i);
        const auto id = "nx-2-" + std::string(32 - n.size(), '0') + n;
        auto e = fx::fixture_entry(5, "nexus/birch\nPlot\n\nBeds " + n, fx::kT0 + 7000 + i);
        e.bus_prompt = "Nexus message from birch (id " + id +
                       ")\nSent: 2026-09-21T13:46:44Z\n\nPlot\n\nBeds " + n;
        e.peer = true;
        st.sessions.at(3).transcript.push_back(std::move(e));
        st.raw_applied["nexus:mail:3:" + id] = 1;
    }
    fx::make_v1_from(v1, st);
}

void run_release(const std::string& base, const std::string& v1, const std::string& to, int round) {
    const std::uint64_t t0 = mig::testing::kT0;

    {
        const int fd = round ? take_lock(v1) : -1;
        if (round && fd < 0) return;
        mig::ImportOptions o;
        o.from = v1;
        o.to = to;
        mig::ImportReport rep;
        const auto imported = mig::run_import(o, rep);
        check(imported.ok(), "the import succeeds: " + imported.message);
        mig::GateOptions g;
        g.from = v1;
        g.to = to;
        mig::GateReport gate_rep;
        if (round) {
            check(mig::release_v1_gate(g, gate_rep).code == mig::StatusCode::Refused,
                  "no release while v1 holds its lock");
            ::close(fd);
        }
        const auto released = mig::release_v1_gate(g, gate_rep);
        check(released.ok(), "the release succeeds: " + released.message);
        check(gate_rep.wakes == 2 && gate_rep.held_messages == 1 && gate_rep.open_turns == 1,
              "and releases what was held back");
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

    nexus::app::bus::ManualClock clock(t0 + 90'000);  // no real time: the clock is an argument
    nexus::app::engine::EngineConfig cfg;
    cfg.state_dir = to;
    cfg.clock_override = &clock;
    std::string answer;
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

        if (round) {
            const auto later = std::count_if(bs.messages.begin(), bs.messages.end(), [](const auto& m) {
                return m.id == "nx-2-00000000000000000000000000000003";
            });
            check(later == (round == 2 ? 1 : 0), "only the second import has the message v1 received on return");
        }
        const auto* birch = eng.drivers().session("2");
        check(birch != nullptr && birch->open_turn == 0 && birch->return_owed >= 1,
              "birch's open v1 turn is cut by the restart recovery, RETURNED owed");
        check(birch != nullptr && birch->queue.size() == 4, "birch's owed prompts are queued");

        const auto* alder = eng.drivers().session("1");
        check(alder != nullptr && alder->queue.size() == 1 && alder->queue[0].text == "And the gate?",
              "alder's queue is the person's prompt");
        check(alder != nullptr && items_with(*alder, held_text) == 0 && items_with(*alder, held_prompt) == 0,
              "the held message has no entry until it is given");

        // No released timer before its time.
        (void)eng.tick_bus();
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
            check(started.is_ok(), "alder's driver starts: " + started.message());
            const std::uint64_t first = alder->open_turn;
            answer = "reply " + std::to_string(first);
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

    if (round) {
        nexus::app::engine::UnifiedServerEngine reopened(cfg);
        const auto opened = reopened.open(false);
        check(opened.ok(), "reopen v2 before returning to v1: " + opened.what);
        if (opened.ok()) {
            const auto* saved = reopened.drivers().session("1");
            check(saved && !answer.empty() && items_with(*saved, answer) == 1,
                  "the queued prompt's answer survives in v2");
        }
        reopened.close();
    }
}

}  // namespace

int main(int argc, char** argv) {
    std::string base = (fs::current_path() / "engine-import-release-XXXXXX").string();
    if (::mkdtemp(base.data()) == nullptr) {
        std::fprintf(stderr, "mkdtemp failed\n");
        return 1;
    }
    char resolved[PATH_MAX];
    if (::realpath(base.c_str(), resolved) != nullptr) base = resolved;
    const std::string v1 = base + "/v1";
    const bool large = argc == 2 && std::string(argv[1]) == "--rehearsal-size";
    if (large) large_fixture(v1);
    else mig::testing::make_v1_for_gate(v1);
    if (large || (argc == 2 && std::string(argv[1]) == "--rehearsal")) {
        // No external effects. v1 still owes its original work on return. Never
        // treat this as a reverse import or replay real work in both servers.
        for (int round : {1, 2}) {
            const auto before = snapshot(v1);
            run_release(base, v1, base + "/v2-" + std::to_string(round), round);
            const int fd = take_lock(v1);
            if (fd < 0) break;
            check(snapshot(v1) == before, "the original v1 tree is unchanged on return");
            mig::testing::v1_appends_message(v1, round == 1 ? 3 : 4);
            check(snapshot(v1) != before, "v1 accepts another record on return");
            ::close(fd);
            if (failures) break;
            std::printf("offline round %d: imported, answered in v2, returned to writable v1\n", round);
        }
    } else {
        run_release(base, v1, base + "/v2", 0);
    }

    std::error_code ec;
    fs::remove_all(base, ec);
    if (failures != 0) {
        std::fprintf(stderr, "app_engine_import_release_test: %d check(s) failed\n", failures);
        return 1;
    }
    std::printf("app_engine_import_release_test: all checks passed\n");
    return 0;
}

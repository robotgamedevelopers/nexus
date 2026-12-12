// The drivers' side of the swap (src/server/drivers.h swappable, swapSessions, adopt; docs/builds.md "The swap";
// models/handover/Handover.tla SrvSwap, SwapKeepsWork, PromptOnce): a turn is cut in the middle, with a line of the
// driver's output half read, and handed to a new Drivers over the same store and the same driver process, through the
// swap record's text (encodeSwapRecord, decodeSwapRecord). The new image writes nothing to the driver (no prompt sent
// again, no stop), cuts nothing (no interrupted prompt), shows what the old one showed, and reads on from the half
// line; then the run goes on exactly as a run with no swap does: the same sends, the same sessions shown.
//
// In memory only: the store on store::MemFs, the driver a fake process behind Drivers::Host, the time a constant.
// The exec is stood in for by destroying the old Drivers, Hub and store with the host frozen (an exec runs no
// destructor: the driver is never closed, killed or reaped by the image before).
//
// And a native send to an AI outside Nexus (src/server/bus_relay.h, models/BusRelay.tla): read from the driver,
// refused or handed to a fake nova-bus that records its words, and answered once nova-bus has finished; never sent
// twice, and no swap while it runs.
//
//   drivers_swap_test           runs every group
//   drivers_swap_test <group>   runs one: midturn refusals relay archived loaded_held ...

#include <errno.h>
#include <signal.h>
#include <sys/stat.h>

#include <algorithm>
#include <cstdio>
#include <cstring>
#include <deque>
#include <fstream>
#include <future>
#include <map>
#include <memory>
#include <optional>
#include <set>
#include <string>
#include <string_view>
#include <vector>

#include "accounts/registry.h"
#include "driver/protocol.h"
#include "server/drivers.h"
#include "server/durable.h"
#include "server/swap_record.h"
#include "store/fs.h"
#include "sync/actions.h"
#include "sync/hub.h"
#include "drivers_swap_rig.h"

namespace {

using namespace nexus;
using namespace nexus::server;

int failures = 0;

#define CHECK(cond)                                                                       \
    do {                                                                                  \
        if (!(cond)) {                                                                    \
            std::fprintf(stderr, "%s:%d: CHECK failed: %s\n", __FILE__, __LINE__, #cond); \
            ++failures;                                                                   \
        }                                                                                 \
    } while (0)

using namespace swap_rig;

struct Run {
    store::MemFs fs;
    FakeHost host;
    Image image;
    sync::SessionId id = 0;
    pid_t pid = -1;
    std::uint64_t turn = 0;
    std::uint64_t num = 0;

    FakeHost::Proc& proc() { return *host.find(pid); }

    void send(const std::string& text, sync::ActionKind kind = sync::ActionKind::Send) {
        sync::Action a;
        a.num = ++num;
        a.kind = kind;
        a.session = id;
        a.text = text;
        std::string why;
        CHECK(image.hub->apply(a, &why, "window"));
        CHECK(image.serve());
    }

    // Boot, a session for ada, its driver's hello (naming native-bus, with nativeBus), and a prompt sent: the driver is
    // in a turn.
    void begin(bool nativeBus = false, bool canSteer = false) {
        std::string why;
        CHECK(image.open(fs, host, nullptr, &why));
        sync::Action ensure;
        ensure.num = ++num;
        ensure.kind = sync::ActionKind::Ensure;
        ensure.aiName = "ada";
        CHECK(image.hub->apply(ensure, &why, "window"));
        CHECK(image.serve());
        const std::vector<sync::SessionId> ids = image.store->ids();
        CHECK(ids.size() == 1);
        if (ids.empty()) return;
        id = ids[0];
        // The driver starts for the first prompt; its hello lets the prompt be written.
        send("first prompt");
        pid = image.drivers->pid(id);
        CHECK(pid > 0);
        if (pid <= 0) return;
        CHECK(image.drivers->supervisor(id)->phase() == Phase::Starting);
        std::string starting;
        CHECK(!image.drivers->swappable(&starting));
        CHECK(contains(starting, "is starting"));
        std::vector<std::string> features{"limit"};
        if (nativeBus) features.push_back("native-bus");
        if (canSteer) features.insert(features.end(), {"steer", "settled"});
        proc().out += driver::encode(driver::Hello{1, image.harness, features}).line;
        proc().out += driver::encode(driver::Credential{driver::Billing::Subscription, "max"}).line;
        CHECK(image.serve());
        CHECK(image.drivers->supervisor(id)->phase() == Phase::Working);
        turn = image.drivers->supervisor(id)->state().openTurn;
        CHECK(turn != 0);
    }

    // The driver's output so far: a whole line and half of the next.
    std::string half() const { return driver::encode(driver::Text{turn, "second half of it"}).line; }
    void outputBeforeCut() {
        proc().out += driver::encode(driver::Text{turn, "part one; "}).line;
        const std::string h = half();
        proc().out += h.substr(0, h.size() / 2);
        CHECK(image.serve());
        CHECK(proc().out.empty());
    }

    // The rest: the half line's end and the turn done.
    void finishTurn() {
        const std::string h = half();
        proc().out += h.substr(h.size() / 2);
        proc().out += driver::encode(driver::Done{turn, driver::Outcome::Ok, {}, {}}).line;
        CHECK(image.serve());
    }

    void secondTurn() {
        send("second prompt");
        const std::uint64_t t2 = image.drivers->supervisor(id)->state().openTurn;
        CHECK(t2 != 0 && t2 != turn);
        proc().out += driver::encode(driver::Text{t2, "answer two"}).line;
        proc().out += driver::encode(driver::Done{t2, driver::Outcome::Ok, {}, {}}).line;
        CHECK(image.serve());
        CHECK(image.drivers->supervisor(id)->phase() == Phase::Idle);
    }
};

// The record's sessions through its text, as the exec carries them.
std::vector<SwapSession> throughText(const std::vector<SwapSession>& sessions) {
    SwapRecord r;
    r.from = std::string(64, 'a');
    r.binary = "/s/builds/a/bin/nexus-server";
    r.storeLock = 3;
    r.dir = 4;
    r.sessions = sessions;
    SwapRecord back;
    std::string why;
    if (!decodeSwapRecord(encodeSwapRecord(r), &back, &why)) {
        std::fprintf(stderr, "drivers_swap_test: the record does not read back: %s\n", why.c_str());
        ++failures;
        return {};
    }
    CHECK(back == r);
    return back.sessions;
}

void testMidturn() {
    // The run with no swap.
    Run plain;
    plain.begin();
    plain.outputBeforeCut();
    plain.finishTurn();
    CHECK(plain.image.drivers->supervisor(plain.id)->phase() == Phase::Idle);
    const std::vector<std::string> plainAtDone = plain.host.events;
    const sync::Sessions plainShownAtDone = plain.image.hub->state();
    plain.secondTurn();

    // The same run, swapped at the cut, under a server that retires claude's drivers at idle (`retire-at-idle claude`).
    Run swapped;
    swapped.image.retireAtIdle = std::set<std::string>{"claude"};
    swapped.begin();
    swapped.outputBeforeCut();
    std::string why;
    CHECK(swapped.image.drivers->swappable(&why));
    const std::vector<SwapSession> sessions = throughText(swapped.image.drivers->swapSessions());
    CHECK(sessions.size() == 1);
    CHECK(!sessions.empty() && sessions[0].process && !sessions[0].process->reader.partial.empty());
    const sync::Sessions shownBefore = swapped.image.hub->state();
    const std::vector<std::string> toldBefore = swapped.host.events;
    swapped.image.vanish(swapped.host);
    CHECK(swapped.image.open(swapped.fs, swapped.host, &sessions, &why));
    // Nothing was told to the driver, nothing was started or killed, and the sessions show as they did.
    CHECK(swapped.host.events == toldBefore);
    CHECK(swapped.image.hub->state() == shownBefore);
    CHECK(swapped.image.drivers->pid(swapped.id) == swapped.pid);
    CHECK(swapped.image.drivers->supervisor(swapped.id)->phase() == Phase::Working);
    CHECK(swapped.image.drivers->supervisor(swapped.id)->state().openTurn == swapped.turn);
    CHECK(swapped.proc().alive);
    CHECK(swapped.image.drivers->supervisor(swapped.id)->staleBuild());
    swapped.finishTurn();

    // To the turn's done, the swapped run is the plain run: every word, nothing written again, nothing ended.
    CHECK(swapped.host.events == plainAtDone);
    CHECK(swapped.image.hub->state() == plainShownAtDone);
    for (const std::string& e : swapped.host.events) {
        CHECK(e.rfind("kill ", 0) != 0);
        CHECK(e.rfind("invalid ", 0) != 0);
    }
    std::size_t sends = 0;
    for (const std::string& e : swapped.host.events) sends += e.rfind("send ", 0) == 0 ? 1 : 0;
    CHECK(sends == 1);  // the prompt sent once (PromptOnce)
    // Then the driver of the build before, idle, is retired quietly: its input closed, nothing shown.
    CHECK(swapped.image.drivers->supervisor(swapped.id)->phase() == Phase::Ending);
    CHECK(!swapped.proc().inOpen);
}

void testRefusals() {
    // Not swappable while a driver is starting (its hello not in yet): checked in Run::begin.
    // Not swappable while the drivers are held (a pass in the middle of its batch).
    {
        Run r;
        r.begin();
        std::string why;
        CHECK(r.image.drivers->swappable(&why));
        r.image.drivers->hold();
        CHECK(!r.image.drivers->swappable(&why));
        CHECK(!why.empty());
        r.image.drivers->release(kNow);
        CHECK(r.image.drivers->swappable(&why));
    }
    // Adopt drops an entry for a session the store does not hold, loudly, and adopts every other entry: no single entry
    // refuses the record (SwapAdopt.tla SwapKeepsAdoptable). The count is of the drivers adopted.
    {
        Run r;
        r.begin();
        std::string why;
        std::vector<SwapSession> sessions = r.image.drivers->swapSessions();
        r.image.vanish(r.host);
        std::vector<SwapSession> unknown = sessions;
        unknown.push_back(sessions[0]);
        unknown[1].id = r.id + 40;
        unknown[1].process.reset();
        Image other;
        CHECK(other.open(r.fs, r.host, &unknown, &why));
        CHECK(std::any_of(other.logged.begin(), other.logged.end(), [&](const std::string& l) {
            return contains(l, "session " + std::to_string(r.id + 40) + ": the swap record's entry for this session is "
                               "dropped: the store does not hold the session");
        }));
        CHECK(other.adoptedCount == 1);
        CHECK(other.drivers->pid(r.id) == r.pid);
        CHECK(other.drivers->supervisor(r.id)->phase() == Phase::Working);
        CHECK(r.proc().alive);
        other.vanish(r.host);
    }
    // An entry whose reader state does not restore, its session still held, mid-turn. Nothing of it is touched by
    // adopt: its driver lives and its descriptors stay open until endDropped (the image serves), so a refusal in
    // between hands the build gone back a whole record (witness WSwapAdoptDropEarly). Then its whole tree is ended (a
    // background job in a group of its own included, as any driver's end), its driver collected once exited, and the
    // session goes through the start's own path: its open turn is recovered by a fresh driver, never left idle
    // (witness WSwapAdoptDroppedIdle).
    {
        Run r;
        r.begin();
        std::string why;
        std::vector<SwapSession> sessions = r.image.drivers->swapSessions();
        r.image.vanish(r.host);
        sessions[0].process->reader.lineNumber = 0;
        const pid_t job = 900;
        r.host.rows = {ProcRow{r.pid, 1, r.pid, 1, "driver", false}, ProcRow{job, r.pid, job, 2, "zsh", false}};
        Image third;
        third.endDroppedAtOpen = false;
        const std::size_t eventsBefore = r.host.events.size();
        CHECK(third.open(r.fs, r.host, &sessions, &why));
        CHECK(r.proc().alive && r.proc().inOpen);
        CHECK(r.host.events.size() == eventsBefore);   // nothing signalled, closed or started by adopt
        CHECK(third.drivers->supervisor(r.id) == nullptr);
        std::size_t adopted = 9;
        CHECK(third.drivers->endDropped(kNow, &adopted, &why));
        CHECK(adopted == 0);
        CHECK(!r.proc().alive);
        CHECK(std::find(r.host.groupsSignalled.begin(), r.host.groupsSignalled.end(), job) !=
              r.host.groupsSignalled.end());
        CHECK(std::find(r.host.groupsSignalled.begin(), r.host.groupsSignalled.end(), r.pid) !=
              r.host.groupsSignalled.end());
        CHECK(std::any_of(third.logged.begin(), third.logged.end(), [](const std::string& l) {
            return contains(l, "is dropped: its driver output reader cannot be where the record says");
        }));
        // The session recovered through start(): a supervisor, and a fresh driver for its open turn.
        CHECK(third.drivers->supervisor(r.id) != nullptr);
        CHECK(third.drivers->pid(r.id) > 0 && third.drivers->pid(r.id) != r.pid);
        // The dropped driver is collected by serve, without waiting.
        CHECK(third.serve());
        CHECK(std::any_of(third.logged.begin(), third.logged.end(), [&](const std::string& l) {
            return contains(l, "driver " + std::to_string(r.pid) + " of the dropped swap record entry exited");
        }));
        third.vanish(r.host);
    }
}

// A session archived (Command-W: a close that says "archive") while another session's driver works, then a swap
// (the studio, 2026-12-05: session 6 archived at 02:17, its supervisor kept after its driver exited and named in the
// record of the swap at 02:24; the image swapped to, whose store holds no closed session, refused it, the build gone
// back to refused it too, and every driver ended). No swap point while the archived session's driver is still ending;
// once it has exited the record names only open sessions; and an image given a record that names the closed session
// anyway (a build before this fix wrote it) drops that entry and adopts the working driver, its turn going on
// (SwapAdopt.tla RecordHeld, SwapKeepsAdoptable; witnesses WSwapAdoptRecordClosed, WSwapAdoptAllOrNone,
// WSwapAdoptClosedLive).
void testArchived() {
    Run r;
    r.begin();   // ada's first session, its driver in a turn
    std::string why;
    // A second session of ada's, its driver started and idle.
    sync::Action create;
    create.num = ++r.num;
    create.kind = sync::ActionKind::Create;
    create.aiName = "ada";
    CHECK(r.image.hub->apply(create, &why, "window"));
    CHECK(r.image.serve());
    const std::vector<sync::SessionId> ids = r.image.store->ids();
    CHECK(ids.size() == 2);
    if (ids.size() != 2) return;
    const sync::SessionId archived = ids[0] == r.id ? ids[1] : ids[0];
    sync::Action prompt;
    prompt.num = ++r.num;
    prompt.kind = sync::ActionKind::Send;
    prompt.session = archived;
    prompt.text = "hello";
    CHECK(r.image.hub->apply(prompt, &why, "window"));
    CHECK(r.image.serve());
    const pid_t archivedPid = r.image.drivers->pid(archived);
    CHECK(archivedPid > 0 && archivedPid != r.pid);
    FakeHost::Proc* ap = r.host.find(archivedPid);
    CHECK(ap != nullptr);
    if (ap == nullptr) return;
    ap->out += driver::encode(driver::Hello{1, r.image.harness, {"limit"}}).line;
    CHECK(r.image.serve());
    const std::uint64_t at = r.image.drivers->supervisor(archived)->state().openTurn;
    ap->out += driver::encode(driver::Done{at, driver::Outcome::Ok, {}, {}}).line;
    CHECK(r.image.serve());
    CHECK(r.image.drivers->supervisor(archived)->phase() == Phase::Idle);

    // The archive: the store closes the session, and its driver is told to end.
    sync::Action close;
    close.num = ++r.num;
    close.kind = sync::ActionKind::Close;
    close.session = archived;
    close.text = "archive";   // sync/client.h kArchiveClose
    CHECK(r.image.hub->apply(close, &why, "window"));
    CHECK(r.image.store->closed(archived));
    CHECK(r.image.drivers->pid(archived) == archivedPid);
    // Its driver still ending (input closed, not yet exited): no swap point.
    CHECK(!r.image.drivers->swappable(&why));
    CHECK(contains(why, "was closed and its driver (process " + std::to_string(archivedPid) + ") is still ending"));
    CHECK(contains(why, "ms after the close"));
    // It exits; its supervisor stays in the drivers, as before this fix, and the record leaves it out.
    ap->alive = false;
    CHECK(r.image.serve());
    CHECK(r.image.drivers->pid(archived) <= 0);
    CHECK(r.image.drivers->swappable(&why));
    const std::vector<SwapSession> sessions = throughText(r.image.drivers->swapSessions());
    CHECK(sessions.size() == 1);
    CHECK(!sessions.empty() && sessions[0].id == r.id);

    // A record from a build before the fix names the archived session too.
    std::vector<SwapSession> before = sessions;
    SwapSession named;
    named.id = archived;
    named.sup = r.image.drivers->supervisor(archived)->snapshot();
    before.push_back(named);
    const std::vector<SwapSession> carried = throughText(before);
    const std::vector<std::string> toldBefore = r.host.events;
    r.image.vanish(r.host);
    CHECK(r.image.open(r.fs, r.host, &carried, &why));
    CHECK(std::any_of(r.image.logged.begin(), r.image.logged.end(), [&](const std::string& l) {
        return contains(l, "session " + std::to_string(archived) + ": the swap record's entry for this session is "
                           "dropped: the session is closed");
    }));
    // The working driver goes on: the same process, its turn open, nothing written to it, nothing killed.
    CHECK(r.host.events == toldBefore);
    CHECK(r.image.drivers->pid(r.id) == r.pid);
    CHECK(r.proc().alive);
    CHECK(r.image.drivers->supervisor(r.id)->phase() == Phase::Working);
    CHECK(r.image.drivers->supervisor(r.id)->state().openTurn == r.turn);
    r.outputBeforeCut();
    r.finishTurn();
    for (const std::string& e : r.host.events) CHECK(e.rfind("kill " + std::to_string(r.pid), 0) != 0);
}

// A session told present before the drivers adopt (the start tells the primary conversation so before adoption), with
// a prompt queued behind the open turn: nothing is made for it ahead of the adoption. A supervisor made then would cut
// the open turn the record carries, start a second driver on the same session, and be dropped by the adoption with
// that driver left running.
void testPresentFirst() {
    Run r;
    r.begin();
    sync::Action q;
    q.num = ++r.num;
    q.kind = sync::ActionKind::Queue;
    q.session = r.id;
    q.text = "queued behind the turn";
    std::string why;
    CHECK(r.image.hub->apply(q, &why, "window"));
    CHECK(r.image.serve());
    CHECK(r.image.drivers->supervisor(r.id)->phase() == Phase::Working);
    const std::vector<SwapSession> sessions = throughText(r.image.drivers->swapSessions());
    const std::vector<std::string> toldBefore = r.host.events;
    r.image.vanish(r.host);
    r.image.presentFirst = {r.id};
    CHECK(r.image.open(r.fs, r.host, &sessions, &why));
    CHECK(r.host.events == toldBefore);     // no driver started, nothing written or killed
    CHECK(r.image.drivers->pid(r.id) == r.pid);
    CHECK(r.image.drivers->supervisor(r.id)->state().openTurn == r.turn);
    const sync::StoredSession* stored = r.image.store->find(r.id);
    CHECK(stored != nullptr && stored->driver.openTurn == r.turn);  // the turn is not cut in the store
    CHECK(stored != nullptr && stored->queue.size() == 1);
}

void testRelay() {
    std::vector<std::pair<std::string, std::string>> runs;   // nova-bus's words and input, each time it ran
    CommandResult next;
    next.end = CommandResult::End::Exited;
    next.out = "outside 1730800000000-7\n";
    std::deque<std::packaged_task<CommandResult()>> held;    // the sends started, run when the test says
    Run r;
    r.image.busRun = [&](const nexus::Command& c, int, std::string_view input) {
        std::string words = c.program;
        for (const auto& a : c.arguments) words += " " + a;
        runs.push_back({words, std::string(input)});
        return next;
    };
    r.image.busSpawn = [&](std::function<CommandResult()> job) {
        std::packaged_task<CommandResult()> task(std::move(job));
        auto result = task.get_future();
        held.push_back(std::move(task));
        return result;
    };
    r.begin(true);
    (void)r.image.hub->setBusSenders({{"ada", {"outside"}}});   // ada's roster: outside, an AI of the fleet only
    r.image.drivers->setBusRoutes({}, false, {{"ada", "127.0.0.1:6380"}});
    const auto results = [&] {
        std::vector<driver::BusResult> out;
        for (const auto& m : r.proc().got)
            if (const auto* b = std::get_if<driver::BusResult>(&m)) out.push_back(*b);
        return out;
    };
    const auto busSend = [&](const std::string& nonce, const std::string& to) {
        r.proc().out += driver::encode(driver::BusSend{r.turn, nonce, to, "Review", "Please check.", {}}).line;
        CHECK(r.image.serve());
    };
    const auto runHeld = [&] {
        CHECK(held.size() == 1);
        if (held.empty()) return;
        auto task = std::move(held.front());
        held.pop_front();
        task();
        CHECK(r.image.serve());
    };
    const std::string first(32, 'a'), second(32, 'b'), third(32, 'c'), fourth(32, 'd');

    // To a name in the AI's roster that is not a Nexus AI: handed to nova-bus, run once with the AI's own name, the
    // hook's environment and nothing else, the body on its input; answered only once it has ended, and no swap
    // while it runs.
    busSend(first, "outside");
    CHECK(held.size() == 1 && runs.empty() && results().empty());
    std::string why;
    CHECK(!r.image.drivers->swappable(&why) && contains(why, "being sent on the message bus"));
    busSend(first, "outside");   // the same send read again: still one
    CHECK(held.size() == 1);
    runHeld();
    CHECK(runs.size() == 1);
    CHECK(!runs.empty() && runs[0].first == "/usr/bin/env -i HOME=/home PATH=/opt/homebrew/bin:/usr/local/bin:/usr/bin:/bin "
                                            "NOVA_BUS_REDIS=127.0.0.1:6380 NOVA_BUS_USER=bus /home/.local/bin/nova-secrets "
                                            "exec --only NOVA_BUS_PASSWORD -- /home/.local/bin/nova-bus send --as ada "
                                            "--to outside -- Review -");
    CHECK(!runs.empty() && runs[0].second == "Please check.\n");
    auto told = results();
    CHECK(told.size() == 1);
    CHECK(!told.empty() && told[0] == (driver::BusResult{first, "Sent to outside on the message bus as ada (id 1730800000000-7).", ""}));
    CHECK(r.image.drivers->swappable(&why));

    // A name in neither list: refused at once, saying why, and nothing run.
    busSend(second, "stranger");
    told = results();
    CHECK(told.size() == 2 && told.back().nonce == second && told.back().receipt.empty() &&
          contains(told.back().error, "stranger is not an AI of this nexus and not in your message bus roster"));
    CHECK(held.empty() && runs.size() == 1);

    // nova-bus refuses it: the AI is told why, and the message sent again (a new nonce) goes.
    next = CommandResult{};
    next.end = CommandResult::End::Exited;
    next.code = 1;
    next.err = "SEND FAILED to=outside: no such recipient\n";
    busSend(third, "outside");
    runHeld();
    told = results();
    CHECK(told.size() == 3 && told.back().nonce == third && told.back().receipt.empty() &&
          contains(told.back().error, "Not sent to outside: SEND FAILED to=outside: no such recipient"));
    next.code = 0;
    next.err.clear();
    next.out = "outside 1730800000000-9\n";
    busSend(fourth, "outside");
    runHeld();
    told = results();
    CHECK(told.size() == 4 && told.back().nonce == fourth && contains(told.back().receipt, "(id 1730800000000-9)"));
    CHECK(runs.size() == 3);
}

// Adopted under a configuration that differs from the one the image before ran: the work is held to the new one, as a
// reload would hold it. A turn running on a driver started unlimited, adopted where ada is limited now, is stopped
// through the person's stop; so is one adopted where ada is no longer in ais.json. Adopted where nothing changed,
// nothing is written (testMidturn).
void testNewConfig() {
    for (const bool removed : {false, true}) {
        Run r;
        r.image.registry.ais[0].limit = false;
        r.begin();
        CHECK(r.image.drivers->supervisor(r.id)->phase() == Phase::Working);
        const std::vector<SwapSession> sessions = throughText(r.image.drivers->swapSessions());
        const std::vector<std::string> toldBefore = r.host.events;
        r.image.vanish(r.host);
        if (removed) {
            r.image.registry.ais.clear();
        } else {
            r.image.registry.ais[0].limit = true;
        }
        std::string why;
        CHECK(r.image.open(r.fs, r.host, &sessions, &why));
        std::vector<std::string> told = toldBefore;
        told.push_back("stop " + std::to_string(r.turn));
        CHECK(r.host.events == told);   // the open turn stopped, nothing else written, no driver started
        CHECK(r.image.drivers->supervisor(r.id)->phase() == Phase::Stopping);
        CHECK(r.image.drivers->pid(r.id) == r.pid);
    }
}

// Two helpers, one per build, each an executable file in the test's working directory: the build a driver was started
// from is the one whose helper its hello was answered with (Drivers::readSome, ServerInfo).
std::string helperOf(const std::string& build) {
    const std::string dir = "drivers-swap-stale-" + build;
    ::mkdir(dir.c_str(), 0755);
    const std::string path = dir + "/nexus-tools";
    std::ofstream(path) << "#!/bin/sh\nexit 0\n";
    CHECK(::chmod(path.c_str(), 0755) == 0);
    return path;
}

// The helper paths a driver was told at its hello (ServerInfo::toolkit), in order.
std::vector<std::string> toldToolkit(const FakeHost::Proc& p) {
    std::vector<std::string> out;
    for (const driver::ServerMessage& m : p.got)
        if (const auto* info = std::get_if<driver::ServerInfo>(&m)) out.push_back(info->toolkit);
    return out;
}

// A run of build a whose turn has ended, swapped to build b: what the record carries, the image vanished.
std::vector<SwapSession> swapToB(Run& r) {
    const std::vector<SwapSession> sessions = throughText(r.image.drivers->swapSessions());
    r.image.vanish(r.host);
    r.image.build = "b";
    r.image.toolkit = helperOf("b");
    r.image.from = "a";
    r.image.logged.clear();
    return sessions;
}

bool loggedRetired(const Image& image, pid_t pid) {
    const std::string want = "driver " + std::to_string(pid) + " retired at idle: it runs build a, the server b";
    return std::any_of(image.logged.begin(), image.logged.end(),
        [&](const std::string& l) { return l.find(want) != std::string::npos; });
}

// A driver adopted idle from the build before is retired at the adoption, quietly: its input closed, nothing shown in
// the transcript, the AI idle (never red), no failed start, the log naming both builds. The next prompt starts a driver
// of the new build, which is told the new build's helpers at its hello, resuming the same session; it is never retired.
void testStaleIdle() {
    Run r;
    r.image.retireAtIdle = std::set<std::string>{"claude"};   // as a server configured `retire-at-idle claude`
    r.image.build = "a";
    r.image.toolkit = helperOf("a");
    r.begin();
    CHECK(toldToolkit(r.proc()) == std::vector<std::string>{helperOf("a")});
    r.proc().out += driver::encode(driver::Done{r.turn, driver::Outcome::Ok, {}, {}}).line;
    CHECK(r.image.serve());
    CHECK(r.image.drivers->supervisor(r.id)->phase() == Phase::Idle);
    const std::size_t entries = r.image.store->find(r.id)->transcript.size();
    const std::vector<SwapSession> sessions = swapToB(r);
    std::string why;
    CHECK(r.image.open(r.fs, r.host, &sessions, &why));
    const Supervisor* sup = r.image.drivers->supervisor(r.id);
    CHECK(sup->phase() == Phase::Ending && sup->retiring());
    CHECK(!r.proc().inOpen);
    CHECK(loggedRetired(r.image, r.pid));
    CHECK(r.image.store->find(r.id)->transcript.size() == entries);   // nothing in the transcript
    const sync::SessionView* shown = r.image.hub->state().find(r.id);
    CHECK(shown != nullptr && shown->activity == sync::Activity::Idle);
    // Collected: no failed start, nothing red, nothing owed.
    CHECK(r.image.serve());
    CHECK(r.image.drivers->pid(r.id) == -1);
    sup = r.image.drivers->supervisor(r.id);
    CHECK(sup->phase() == Phase::None && sup->failedStarts() == 0 && !sup->crashed() && !sup->owed());
    shown = r.image.hub->state().find(r.id);
    CHECK(shown != nullptr && shown->activity == sync::Activity::Idle);
    // The next prompt: a driver of build b, told b's helpers at its hello, sent the prompt once.
    const pid_t old = r.pid;
    r.send("after the swap");
    r.pid = r.image.drivers->pid(r.id);
    CHECK(r.pid > 0 && r.pid != old);
    if (r.pid <= 0 || r.pid == old) return;
    r.proc().out += driver::encode(driver::Hello{1, "claude", {"limit"}}).line;
    CHECK(r.image.serve());
    const std::vector<std::string> told = toldToolkit(r.proc());
    CHECK(told == std::vector<std::string>{helperOf("b")});
    CHECK(!r.proc().got.empty() && std::holds_alternative<driver::ServerInfo>(r.proc().got.front()));
    std::size_t sends = 0;
    for (const std::string& e : r.host.events) sends += e.find("send ") == 0 && e.find("after the swap") != std::string::npos;
    CHECK(sends == 1);
    sup = r.image.drivers->supervisor(r.id);
    CHECK(sup->phase() == Phase::Working && !sup->staleBuild());
}

// Follow a held goal through the window action, policy, store, supervisor and driver protocol.
void testQueuedGoal() {
    for (bool intoTurn : {false, true}) {
        Run codex;
        codex.image.harness = "codex";
        codex.begin(false, intoTurn);
        if (codex.pid <= 0) return;
        const auto written = codex.proc().got.size();
        codex.send("/goal held objective", sync::ActionKind::Queue);
        const auto* held = codex.image.store->find(codex.id);
        CHECK(held && held->driver.queuedGoals == std::vector<std::uint64_t>{0});
        CHECK(codex.proc().got.size() == written);
        if (intoTurn) codex.send("", sync::ActionKind::TakeQueue);
        else {
            codex.proc().out += driver::encode(driver::Done{codex.turn, driver::Outcome::Ok, {}, {}}).line;
            CHECK(codex.image.serve());
        }
        auto& messages = codex.proc().got;
        CHECK(messages.size() == written + 1);
        if (messages.size() != written + 1) continue;
        if (intoTurn) {
            const auto* m = std::get_if<driver::Steer>(&messages.back());
            CHECK(m && m->goalCommand && m->text == "/goal held objective");
        } else {
            const auto* m = std::get_if<driver::Send>(&messages.back());
            CHECK(m && m->goalCommand && m->prompt == "/goal held objective");
        }
        const auto* delivered = codex.image.store->find(codex.id);
        CHECK(delivered && delivered->queue.empty() && delivered->driver.queuedGoals.empty() && delivered->info.goal.empty());
    }
}

// A driver adopted mid-turn from the build before runs its turn to the done, every word, nothing written to it; then,
// idle, it is retired, and a prompt queued while it ends starts the new build's driver.
void testStaleWorking() {
    // A working Codex driver from the earlier build may ignore the new field. The person's
    // command is not sent until the replacement can receive it intact; the server log says so, and nothing of the
    // server's own is written into the conversation (AGENTS.md): red with the old notice planted back.
    {
        Run codex;
        codex.image.harness = "codex";
        codex.image.build = "a";
        codex.begin();
        auto sessions = swapToB(codex);
        std::string why;
        CHECK(codex.image.open(codex.fs, codex.host, &sessions, &why));
        auto before = codex.host.events;
        codex.send("/goal clear");
        CHECK(codex.host.events == before);
        auto* tab = codex.image.store->find(codex.id);
        CHECK(tab && !tab->transcript.empty() && tab->transcript.back()->text == "/goal clear");
        if (tab)
            for (const auto& e : tab->transcript) CHECK(!contains(e->text, "older build"));
        codex.proc().out += driver::encode(driver::Done{codex.turn, driver::Outcome::Ok, {}, {}}).line;
        CHECK(codex.image.serve());
        CHECK(codex.image.serve());  // collect the retiring process
        CHECK(codex.image.drivers->pid(codex.id) == -1);
        const auto oldPid = codex.pid;
        codex.send("/goal clear");
        codex.pid = codex.image.drivers->pid(codex.id);
        CHECK(codex.pid > 0 && codex.pid != oldPid);
        if (codex.pid > 0) {
            codex.proc().out += driver::encode(driver::Hello{1, "codex", {"limit"}}).line;
            CHECK(codex.image.serve());
            auto& lines = codex.proc().got;
            CHECK(std::any_of(lines.begin(), lines.end(), [](const auto& m) {
                const auto* send = std::get_if<driver::Send>(&m);
                return send && send->goalCommand && send->prompt == "/goal clear";
            }));
        }
    }
    Run r;
    r.image.retireAtIdle = std::set<std::string>{"claude"};
    r.image.build = "a";
    r.image.toolkit = helperOf("a");
    r.begin();
    const std::vector<SwapSession> sessions = swapToB(r);
    const std::vector<std::string> toldBefore = r.host.events;
    std::string why;
    CHECK(r.image.open(r.fs, r.host, &sessions, &why));
    CHECK(r.host.events == toldBefore);
    CHECK(r.proc().inOpen && r.image.drivers->supervisor(r.id)->phase() == Phase::Working);
    CHECK(!loggedRetired(r.image, r.pid));
    r.proc().out += driver::encode(driver::Text{r.turn, "every word"}).line;
    r.proc().out += driver::encode(driver::Done{r.turn, driver::Outcome::Ok, {}, {}}).line;
    CHECK(r.image.serve());
    CHECK(r.host.events == toldBefore);         // nothing written to it, nothing ended
    CHECK(!r.proc().inOpen && loggedRetired(r.image, r.pid));
    CHECK(r.image.drivers->supervisor(r.id)->phase() == Phase::Ending);
    // Queued while it ends: it waits, and starts the driver of build b once the old one is collected.
    sync::Action q;
    q.num = ++r.num;
    q.kind = sync::ActionKind::Queue;
    q.session = r.id;
    q.text = "queued while it ends";
    CHECK(r.image.hub->apply(q, &why, "window"));
    CHECK(r.image.serve());
    const pid_t fresh = r.image.drivers->pid(r.id);
    CHECK(fresh > 0 && fresh != r.pid);
    if (fresh <= 0 || fresh == r.pid) return;
    r.pid = fresh;
    r.proc().out += driver::encode(driver::Hello{1, "claude", {"limit"}}).line;
    CHECK(r.image.serve());
    CHECK(toldToolkit(r.proc()) == std::vector<std::string>{helperOf("b")});
    CHECK(r.host.events.back().find("queued while it ends") != std::string::npos);
    const Supervisor* sup = r.image.drivers->supervisor(r.id);
    CHECK(sup->failedStarts() == 0 && !sup->crashed());
}

// A driver adopted idle from the build before whose harness does not report all its live work between turns (Claude's,
// by default: its Monitor watchers and session schedules) is never retired: its input stays open, and it runs on until
// its next natural restart; `nexus-server stale` names it and why (Drivers::staleReport).
void testStaleKeptClaude() {
    Run r;
    r.image.build = "a";
    r.image.toolkit = helperOf("a");
    r.begin();
    r.proc().out += driver::encode(driver::Done{r.turn, driver::Outcome::Ok, {}, {}}).line;
    CHECK(r.image.serve());
    const std::vector<SwapSession> sessions = swapToB(r);
    std::string why;
    CHECK(r.image.open(r.fs, r.host, &sessions, &why));
    CHECK(r.image.serve());
    CHECK(r.image.serve());
    const Supervisor* sup = r.image.drivers->supervisor(r.id);
    CHECK(sup->phase() == Phase::Idle && sup->staleBuild() && !sup->retiring());
    CHECK(r.proc().inOpen && !loggedRetired(r.image, r.pid));
    CHECK(r.image.drivers->pid(r.id) == r.pid);
    const std::vector<std::string> report = r.image.drivers->staleReport();
    CHECK(report.size() == 1);
    CHECK(!report.empty() && report[0] == "session " + std::to_string(r.id) + " ada (claude): driver " +
                              std::to_string(r.pid) + " runs build a, kept: its harness runs work between turns its "
                              "driver does not report");
}

// Refuse the sign-out before retiring any driver if the login is still in use between turns.
void testLogoutWaitsForWork() {
    Run r;
    r.begin();
    const auto account = r.image.drivers->supervisor(r.id)->driverAccount();
    r.proc().out += driver::encode(driver::ChildAgents{3, {"worker", ""}}).line;
    r.proc().out += driver::encode(driver::Busy{true}).line;
    r.proc().out += driver::encode(driver::Done{r.turn, driver::Outcome::Ok, {}, {}}).line;
    CHECK(r.image.serve());
    CHECK(r.image.drivers->supervisor(r.id)->phase() == Phase::Idle);
    const auto why = r.image.drivers->retireForSignOut(account);
    CHECK(r.proc().inOpen && contains(why, "ada") && contains(why, "session " + std::to_string(r.id)));
    CHECK(contains(why, "worker") && contains(why, "unnamed tasks: 2"));
    CHECK(contains(why, "/stop") && contains(why, "/logout"));
    r.proc().out += driver::encode(driver::ChildAgents{0}).line;
    CHECK(r.image.serve());
    const auto busy = r.image.drivers->retireForSignOut(account);
    CHECK(r.proc().inOpen && contains(busy, "session " + std::to_string(r.id) + ", harness busy"));
    CHECK(!contains(busy, "worker") && !contains(busy, "unnamed tasks"));
    r.proc().out += driver::encode(driver::Busy{false}).line;
    CHECK(r.image.serve());
    CHECK(r.image.drivers->retireForSignOut(account).empty());
    CHECK(r.image.drivers->supervisor(r.id)->phase() == Phase::Ending);
}

// A driver of a harness retired at idle whose AI says retire_at_idle false in ais.json is kept while it says so; a
// reload that lifts the hold retires it at the next pass.
void testStaleHeld() {
    Run r;
    r.image.retireAtIdle = std::set<std::string>{"claude"};
    r.image.registry.ais.front().retireAtIdle = false;
    r.image.build = "a";
    r.image.toolkit = helperOf("a");
    r.begin();
    r.proc().out += driver::encode(driver::Done{r.turn, driver::Outcome::Ok, {}, {}}).line;
    CHECK(r.image.serve());
    const std::vector<SwapSession> sessions = swapToB(r);
    std::string why;
    CHECK(r.image.open(r.fs, r.host, &sessions, &why));
    CHECK(r.image.serve());
    CHECK(r.proc().inOpen && !loggedRetired(r.image, r.pid));
    const std::vector<std::string> report = r.image.drivers->staleReport();
    CHECK(report.size() == 1 && report[0].find("kept: its AI says retire_at_idle false in ais.json") != std::string::npos);
    accounts::Registry lifted = r.image.registry;
    lifted.ais.front().retireAtIdle = true;
    std::vector<std::string> lines;
    CHECK(r.image.hub->applyAccounts(lifted, "lift the hold", &lines));
    CHECK(r.image.serve());
    CHECK(!r.proc().inOpen && loggedRetired(r.image, r.pid));
    CHECK(r.image.drivers->supervisor(r.id)->phase() == Phase::Ending);
}

} // namespace

// ---- pinned_claude: a harness update holds a Claude line that names no --claude (harness_update.h pinHolds) ----------
// A drivers file from before setup wrote `--claude <path>` has a Claude line that finds its own claude, so a start during
// a Claude update would run the version being tried: the update waited for a hand edit of that file, on every live
// install. While the update pins claude, each start names the pinned file itself (Drivers::resolve); a line that
// already names it is not given a second; another harness is never given one; and with no pin a start runs the line as
// it is.

// The command of the first driver a prompt starts, under `line` as the harness's `driver` line, with `pin` applied (the
// real file of the program a Claude update pinned) for `pinFor`; empty `pin`: none.
std::vector<std::string> startedCommand(const std::string& harness, const std::string& line, const std::string& pin,
                                        const std::string& pinFor) {
    Run r;
    r.image.harness = harness;
    r.image.driverLine = line;
    std::string why;
    CHECK(r.image.open(r.fs, r.host, nullptr, &why));
    if (!pin.empty()) r.image.drivers->pinPrograms({{"/x/claude", pin}}, pinFor);
    sync::Action ensure;
    ensure.num = ++r.num;
    ensure.kind = sync::ActionKind::Ensure;
    ensure.aiName = "ada";
    CHECK(r.image.hub->apply(ensure, &why, "window"));
    CHECK(r.image.serve());
    const std::vector<sync::SessionId> ids = r.image.store->ids();
    CHECK(ids.size() == 1);
    if (ids.empty()) return {};
    r.id = ids[0];
    r.send("first prompt");
    CHECK(r.host.spawned.size() == 1);
    return r.host.spawned.empty() ? std::vector<std::string>{} : r.host.spawned.back();
}

bool hasPair(const std::vector<std::string>& c, const std::string& a, const std::string& b) {
    for (std::size_t i = 0; i + 1 < c.size(); ++i)
        if (c[i] == a && c[i + 1] == b) return true;
    return false;
}

void testPinnedClaude() {
    const std::string real = "/real/versions/2.1.300";
    // A line from before setup named the person's claude: the pinned file is named for the start.
    const auto bare = startedCommand("claude", "/n/node /d/main.js", real, "claude");
    CHECK(hasPair(bare, "--claude", real));
    CHECK(std::count(bare.begin(), bare.end(), "--claude") == 1);
    // With no update running, the line is run as it is (the driver finds its own claude).
    const auto unpinned = startedCommand("claude", "/n/node /d/main.js", "", "");
    CHECK(std::find(unpinned.begin(), unpinned.end(), "--claude") == unpinned.end());
    // A line that names the program: the word is the real file, and no second --claude is added.
    const auto named = startedCommand("claude", "/n/node /d/main.js --claude /x/claude", real, "claude");
    CHECK(hasPair(named, "--claude", real));
    CHECK(std::count(named.begin(), named.end(), "--claude") == 1);
    // A pin for another harness never gives a Claude line one.
    const auto other = startedCommand("claude", "/n/node /d/main.js", real, "codex");
    CHECK(std::find(other.begin(), other.end(), "--claude") == other.end());
}

// An archived session loaded again in the batch whose pass held its driver's signal (Drivers::loaded, release): the
// session archived (its driver's input close held), the pass's serve past the end grace (its SIGTERM held), then the
// load, which kills and collects that driver. Nothing kept for it is carried out at release(): the pid is collected and
// may name another group by then. Plant: drop the erase of held_ in loaded(), and release() signals the pid again.
void testLoadedHeld() {
    Run r;
    r.begin();   // ada's first session, its driver in a turn
    std::string why;
    sync::Action create;
    create.num = ++r.num;
    create.kind = sync::ActionKind::Create;
    create.aiName = "ada";
    CHECK(r.image.hub->apply(create, &why, "window"));
    CHECK(r.image.serve());
    const std::vector<sync::SessionId> ids = r.image.store->ids();
    CHECK(ids.size() == 2);
    if (ids.size() != 2) return;
    const sync::SessionId archived = ids[0] == r.id ? ids[1] : ids[0];
    sync::Action prompt;
    prompt.num = ++r.num;
    prompt.kind = sync::ActionKind::Send;
    prompt.session = archived;
    prompt.text = "hello";
    CHECK(r.image.hub->apply(prompt, &why, "window"));
    CHECK(r.image.serve());
    const pid_t archivedPid = r.image.drivers->pid(archived);
    CHECK(archivedPid > 0 && archivedPid != r.pid);
    FakeHost::Proc* ap = r.host.find(archivedPid);
    CHECK(ap != nullptr);
    if (ap == nullptr) return;
    ap->out += driver::encode(driver::Hello{1, r.image.harness, {"limit"}}).line;
    CHECK(r.image.serve());
    const std::uint64_t at = r.image.drivers->supervisor(archived)->state().openTurn;
    ap->out += driver::encode(driver::Done{at, driver::Outcome::Ok, {}, {}}).line;
    CHECK(r.image.serve());
    CHECK(r.image.drivers->supervisor(archived)->phase() == Phase::Idle);

    // One held pass: the archive, the serve past the end grace, the load.
    r.image.drivers->hold();
    sync::Action close;
    close.num = ++r.num;
    close.kind = sync::ActionKind::Close;
    close.session = archived;
    close.text = "archive";   // sync/client.h kArchiveClose
    CHECK(r.image.hub->apply(close, &why, "window"));
    CHECK(r.image.store->closed(archived));
    bool changed = false;
    CHECK(r.image.drivers->serve(kNow + kFar, &changed));
    CHECK(ap->alive && ap->inOpen);     // the close and the SIGTERM are held
    sync::Action load;
    load.num = ++r.num;
    load.kind = sync::ActionKind::Load;
    load.session = archived;
    CHECK(r.image.hub->apply(load, &why, "window"));
    CHECK(!ap->alive);                  // killed and collected by loaded()
    CHECK(r.image.drivers->pid(archived) <= 0);
    const auto signalled = [&] {
        return std::count(r.host.groupsSignalled.begin(), r.host.groupsSignalled.end(), archivedPid);
    };
    const auto before = signalled();
    CHECK(before > 0);
    r.image.drivers->release(kNow + kFar);
    CHECK(signalled() == before);       // nothing signalled to the collected pid
    CHECK(r.proc().alive);              // the other session's driver goes on
}

void testVersionFeatureAndRouting() {
    auto collectBusResults = [](const FakeHost::Proc& proc) {
        std::vector<driver::BusResult> out;
        for (const auto& m : proc.got) {
            if (const auto* b = std::get_if<driver::BusResult>(&m)) out.push_back(*b);
        }
        return out;
    };
    auto serverFeatures = [](const FakeHost::Proc& proc) {
        for (const auto& m : proc.got) {
            if (const auto* s = std::get_if<driver::ServerInfo>(&m)) return s->features;
        }
        return std::vector<std::string>{};
    };

    // The nonce is 32 lowercase hex characters, as Drivers requires of every house line (a nonce outside 0-9a-f is
    // refused before the handler runs). The reply is an opaque stand-in for the real build's two lines, carried back
    // unchanged: this group tests the routing, not the version, so no version number is written here.
    const std::string reply = "server: S\nclient: C (w1)";

    // With Drivers::Options::version set (even without source/house/ui), "version" is advertised and answered.
    {
        Run r;
        int calls = 0;
        r.image.version = [&](const driver::House& h) {
            ++calls;
            CHECK(h.action == "version");
            return driver::BusResult{h.nonce, reply, ""};
        };
        r.begin();
        const auto feats = serverFeatures(r.proc());
        CHECK(std::find(feats.begin(), feats.end(), "version") != feats.end());
        const std::string nonce(32, 'a');
        driver::House req;
        req.turn = r.turn;
        req.nonce = nonce;
        req.action = "version";
        r.proc().out += driver::encode(req).line;
        CHECK(r.image.serve());
        CHECK(calls == 1);
        const auto got = collectBusResults(r.proc());
        CHECK(got.size() == 1 && got[0] == (driver::BusResult{nonce, reply, ""}));
    }

    // Without Drivers::Options::version, "version" is not advertised and a house version request is refused cleanly.
    {
        Run r;
        r.begin();
        const auto feats = serverFeatures(r.proc());
        CHECK(std::find(feats.begin(), feats.end(), "version") == feats.end());
        const std::string nonce(32, 'b');
        driver::House req;
        req.turn = r.turn;
        req.nonce = nonce;
        req.action = "version";
        r.proc().out += driver::encode(req).line;
        CHECK(r.image.serve());
        const auto got = collectBusResults(r.proc());
        CHECK(got.size() == 1 && got[0].nonce == nonce && got[0].receipt.empty() && !got[0].error.empty());
    }
}

void testDiscordFeatureAndAsyncRouting() {
    auto collectBusResults = [](const FakeHost::Proc& proc) {
        std::vector<driver::BusResult> out;
        for (const auto& m : proc.got) {
            if (const auto* b = std::get_if<driver::BusResult>(&m)) out.push_back(*b);
        }
        return out;
    };
    auto serverFeatures = [](const FakeHost::Proc& proc) {
        for (const auto& m : proc.got) {
            if (const auto* s = std::get_if<driver::ServerInfo>(&m)) return s->features;
        }
        return std::vector<std::string>{};
    };

    // With Drivers::Options::discord set, "discord" is advertised, dispatched asynchronously via startFileJob (so
    // swappable stays false while running), and answered with BusResult once complete.
    {
        Run r;
        std::vector<std::function<void()>> held;
        int calls = 0;
        r.image.runFiles = [&](std::function<void()> work) { held.push_back(std::move(work)); };
        r.image.discord = [&](const std::string& ai, const driver::House& h) {
            ++calls;
            CHECK(ai == "ada" && h.action == "discord" && h.verb == "guilds");
            return driver::BusResult{h.nonce, "100\tNexus HQ", ""};
        };
        r.begin();
        const auto feats = serverFeatures(r.proc());
        CHECK(std::find(feats.begin(), feats.end(), "discord") != feats.end());
        const std::string nonce(32, 'd');
        driver::House req;
        req.turn = r.turn;
        req.nonce = nonce;
        req.action = "discord";
        req.verb = "guilds";
        r.proc().out += driver::encode(req).line;
        CHECK(r.image.serve());
        CHECK(calls == 0 && held.size() == 1);
        r.proc().out += driver::encode(req).line;   // duplicate nonce while in flight stays one job
        CHECK(r.image.serve());
        CHECK(calls == 0 && held.size() == 1);
        std::string why;
        CHECK(!r.image.drivers->swappable(&why) && contains(why, "discord call"));
        held[0]();
        CHECK(calls == 1);
        CHECK(r.image.serve());
        CHECK(r.image.drivers->swappable(&why));
        const auto got = collectBusResults(r.proc());
        CHECK(got.size() == 1 && got[0] == (driver::BusResult{nonce, "100\tNexus HQ", ""}));
    }

    // Without Drivers::Options::discord, "discord" is not advertised and a discord house request is refused cleanly.
    {
        Run r;
        r.begin();
        const auto feats = serverFeatures(r.proc());
        CHECK(std::find(feats.begin(), feats.end(), "discord") == feats.end());
        const std::string nonce(32, 'e');
        driver::House req;
        req.turn = r.turn;
        req.nonce = nonce;
        req.action = "discord";
        req.verb = "guilds";
        r.proc().out += driver::encode(req).line;
        CHECK(r.image.serve());
        const auto got = collectBusResults(r.proc());
        CHECK(got.size() == 1 && got[0].nonce == nonce && got[0].receipt.empty() && !got[0].error.empty());
    }
}

void testCollaboratorAvailability() {
    using namespace driver;
    store::MemFs fs;
    FakeHost host;
    Image img;
    Millis nowMs = 1'796'000'000'000ULL;
    img.clockFn = [&] { return nowMs; };
    img.wallFn = [&] { return nowMs; };
    img.registry = [] {
        accounts::Registry r;
        r.accounts.push_back(accounts::Account{"acct-stella", "claude", accounts::Billing::Subscription});
        r.accounts.push_back(accounts::Account{"acct-emma", "claude", accounts::Billing::Subscription});
        r.ais.push_back(accounts::AI{"stella", {"acct-stella"}, "acct-stella", {}});
        r.ais.push_back(accounts::AI{"emma", {"acct-emma"}, "acct-emma", {}});
        return r;
    }();
    img.tableReader = [](std::string* text, std::string*) {
        *text = "driver claude /fake/driver\nai stella claude /work/stella\nai emma claude /work/emma\n";
        return true;
    };

    std::string why;
    CHECK(img.open(fs, host, nullptr, &why));
    img.hub->goalsWith([&] { return nowMs; });
    const auto serveAll = [&] {
        CHECK(img.drivers->serve(nowMs, nullptr));
        img.hub->deliverHeld();
        img.hub->serveFriendNotes();
        img.hub->creditsTick();
    };
    const auto lastSend = [&](pid_t pid) -> std::optional<Send> {
        FakeHost::Proc* p = host.find(pid);
        if (!p) return std::nullopt;
        for (auto it = p->got.rbegin(); it != p->got.rend(); ++it) {
            if (const auto* s = std::get_if<Send>(&*it)) return *s;
        }
        return std::nullopt;
    };
    std::uint64_t num = 0;
    const auto ensureAi = [&](const std::string& ai) -> sync::SessionId {
        sync::Action a;
        a.num = ++num;
        a.kind = sync::ActionKind::Ensure;
        a.aiName = ai;
        CHECK(img.hub->apply(a, &why, "window"));
        serveAll();
        for (sync::SessionId sid : img.store->ids()) {
            const auto* s = img.store->find(sid);
            if (s && s->info.aiName == ai) return sid;
        }
        return 0;
    };
    const auto finishTurn = [&](pid_t pid, std::uint64_t turn, const std::string& text = {}) {
        auto* p = host.find(pid);
        CHECK(p != nullptr);
        if (!p) return;
        if (!text.empty()) p->out += encode(Text{turn, text}).line + encode(TextEnd{turn}).line;
        p->out += encode(Settled{turn, false}).line +
                  encode(Done{turn, Outcome::Ok, std::nullopt, std::nullopt}).line;
    };
    const auto sendHuman = [&](sync::SessionId sid, const std::string& text) {
        sync::Action a;
        a.num = ++num;
        a.kind = sync::ActionKind::Send;
        a.session = sid;
        a.text = text;
        CHECK(img.hub->apply(a, &why, "window"));
        serveAll();
    };

    const sync::SessionId stella = ensureAi("stella");
    const sync::SessionId emma = ensureAi("emma");
    CHECK(stella != 0 && emma != 0);
    CHECK(img.hub->notifyOff("stella") == 0);   // all friend notifications enabled

    // Establish Stella as an active conversation (!fresh) and declare open reviews assigned to emma.
    sendHuman(stella, "bootstrap");
    const pid_t stellaPid1 = img.drivers->pid(stella);
    CHECK(stellaPid1 > 0);
    host.find(stellaPid1)->out += encode(Hello{1, "claude", {"limit", "steer", "settled"}}).line +
                                  encode(Credential{Billing::Subscription, "max"}).line;
    serveAll();
    finishTurn(stellaPid1, 1, "Ready.");
    serveAll();

    CHECK(img.hub->ledgerAsk(stella, {"declare", {}, "38 reviews assigned to emma", {}, "nexus_own release", {}, {}},
                             why).starts_with("Declared own-1:"));

    // Put Stella mid-turn (turn 2) and Emma mid-turn (turn 1).
    sendHuman(stella, "coordinating PR queue");
    sendHuman(emma, "start reviews");
    const pid_t emmaPid = img.drivers->pid(emma);
    CHECK(emmaPid > 0);
    host.find(emmaPid)->out += encode(Hello{1, "claude", {"limit"}}).line +
                               encode(Credential{Billing::Subscription, "max"}).line;
    serveAll();
    const std::uint64_t emmaTurn1 = img.drivers->supervisor(emma)->state().openTurn;
    CHECK(emmaTurn1 != 0);
    CHECK(img.drivers->supervisor(stella)->state().openTurn == 2);

    // 1. Emma goes offline for credits mid-turn with zero children running and a predicted reset 1h ahead.
    const std::uint64_t resetAtSec = nowMs / 1000 + 3600;
    Error limitErr{"Out of credits", "Wait for reset", emmaTurn1, ErrorCode::UsageLimit, resetAtSec};
    host.find(emmaPid)->out += encode(limitErr).line +
                               encode(Done{emmaTurn1, Outcome::Error, std::nullopt, std::nullopt}).line;
    serveAll();
    CHECK(img.drivers->supervisor(emma)->credits().out);
    CHECK(contains(img.hub->busStatus(stella, "who emma"), "offline\tout of credits"));
    CHECK(contains(img.hub->busStatus(stella, "who emma"), "0 children running now"));

    // 2. Restart Stella's driver mid-turn (process crashes and Supervisor recovers onto a fresh driver).
    host.killGroup(stellaPid1, SIGKILL);
    serveAll();
    CHECK(img.drivers->supervisor(stella)->crashed());
    nowMs += 5000;
    serveAll();
    const pid_t stellaPid2 = img.drivers->pid(stella);
    CHECK(stellaPid2 > 0 && stellaPid2 != stellaPid1);
    host.find(stellaPid2)->out += encode(Hello{1, "claude", {"limit", "steer", "settled"}}).line +
                                  encode(Credential{Billing::Subscription, "max"}).line;
    serveAll();

    // Verify Stella's resumed turn sees "Emma offline for credits; zero children running" AND own-1 stays open!
    const auto resumeSend = lastSend(stellaPid2);
    CHECK(resumeSend.has_value());
    if (resumeSend) {
        CHECK(contains(resumeSend->prompt, "Emma offline for credits; zero children running"));
        CHECK(contains(resumeSend->prompt, "own-1: 38 reviews assigned to emma"));
    }
    CHECK(contains(img.hub->ledgerAsk(stella, {"list", {}, {}, {}, {}, {}, {}}, why),
                   "own-1: 38 reviews assigned to emma"));

    // Finish turn 3 on Stella's restarted driver.
    const std::uint64_t resumeTurn = img.drivers->supervisor(stella)->state().openTurn;
    finishTurn(stellaPid2, resumeTurn, "Noted.");
    serveAll();

    // 3. Advance clock past Emma's predicted resetAt: v1.0.34 resetAt auto-wakeup may open a retry turn, yet
    // Emma MUST stay offline for credits and emit NO recovery update until a turn actually succeeds (Outcome::Ok).
    nowMs = (resetAtSec + 120) * 1000;
    serveAll();
    CHECK(img.drivers->supervisor(emma)->credits().out);
    CHECK(contains(img.hub->busStatus(stella, "who emma"), "offline\tout of credits"));
    sendHuman(stella, "check before real recovery");
    const auto preRecoverySend = lastSend(stellaPid2);
    CHECK(preRecoverySend.has_value());
    if (preRecoverySend) {
        CHECK(!contains(preRecoverySend->prompt, "back online"));
        CHECK(!contains(preRecoverySend->prompt, "has credits again"));
    }
    const std::uint64_t t4 = img.drivers->supervisor(stella)->state().openTurn;
    // Stella finishes turn 4 while leaving 2 background sub-agents running between turns (Bug A!).
    host.find(stellaPid2)->out += encode(ChildAgents{2, {"sub-a", "sub-b"}}).line;
    finishTurn(stellaPid2, t4, "Waiting.");
    serveAll();
    CHECK(img.drivers->supervisor(stella)->activity() == sync::Activity::Working);
    CHECK(!img.drivers->supervisor(stella)->turnOpen());

    // 4. Answer Emma's post-reset turn cleanly (-> Credits::answered()).
    std::uint64_t emmaTurn2 = img.drivers->supervisor(emma)->state().openTurn;
    if (emmaTurn2 == 0) {
        sendHuman(emma, "try again after reset");
        emmaTurn2 = img.drivers->supervisor(emma)->state().openTurn;
    }
    CHECK(emmaTurn2 != 0);
    host.find(emmaPid)->out += encode(Text{emmaTurn2, "Back online."}).line + encode(TextEnd{emmaTurn2}).line +
                               encode(Done{emmaTurn2, Outcome::Ok, std::nullopt, std::nullopt}).line;
    serveAll();
    CHECK(!img.drivers->supervisor(emma)->credits().out);

    // 5. Deliver a Wake / nw-* timed wake while Stella has ChildAgents{2} running between turns:
    // she MUST receive the online recovery immediately AND exactly once (even across sub-agents / queued mail!).
    nowMs += 1000;
    CHECK(img.hub->deliverNote("stella", "nw-check-1", "stella", "Scheduled check", "Check review queue", &why,
                               stella) == sync::Hub::NoteDelivery::Delivered);
    serveAll();
    const auto wakeTurnSend = lastSend(stellaPid2);
    CHECK(wakeTurnSend.has_value());
    if (wakeTurnSend) {
        CHECK(contains(wakeTurnSend->prompt, "Check review queue"));
        CHECK(contains(wakeTurnSend->prompt, "Emma is back online (has credits again)."));
    }
    const std::uint64_t t5 = img.drivers->supervisor(stella)->state().openTurn;
    host.find(stellaPid2)->out += encode(ChildAgents{0}).line;
    finishTurn(stellaPid2, t5, "Sending reviews.");
    serveAll();

    // Subsequent turn sees NO duplicate recovery, and own-1 remains open until explicitly released.
    sendHuman(stella, "next turn");
    const auto afterRecoverySend = lastSend(stellaPid2);
    CHECK(afterRecoverySend.has_value());
    if (afterRecoverySend) {
        CHECK(!contains(afterRecoverySend->prompt, "back online"));
        CHECK(!contains(afterRecoverySend->prompt, "has credits again"));
    }
    const std::uint64_t t6 = img.drivers->supervisor(stella)->state().openTurn;
    finishTurn(stellaPid2, t6);
    serveAll();
    CHECK(contains(img.hub->ledgerAsk(stella, {"list", {}, {}, {}, {}, {}, {}}, why),
                   "own-1: 38 reviews assigned to emma"));
    CHECK(img.hub->ledgerAsk(stella, {"release", "own-1", {}, {}, {}, {}, {}}, why) ==
          "Released own-1: 38 reviews assigned to emma.");

    // 6. Queued bus mail arrival during a turn + harness Wake between turns with background sub-agents:
    sendHuman(stella, "start turn before queued mail");
    const std::uint64_t t7 = img.drivers->supervisor(stella)->state().openTurn;
    // Emma hits usage limit again while Stella is mid-turn and sends Stella a bus message while Stella's turn is open.
    sendHuman(emma, "turn hitting limit again");
    const std::uint64_t emmaTurn3 = img.drivers->supervisor(emma)->state().openTurn;
    host.find(emmaPid)->out += encode(Error{"Out of credits", "Wait", emmaTurn3, ErrorCode::UsageLimit,
                                            nowMs / 1000 + 3600}).line +
                               encode(Done{emmaTurn3, Outcome::Error, std::nullopt, std::nullopt}).line;
    // Queued bus message from emma arrives while Stella's turn 7 is open (queued in waiting without notes).
    CHECK(!img.hub->sendBus(emma, std::string(32, 'a'), "stella", "Queued work", "Please review.", {}, why).empty());
    serveAll();
    // Finish turn 7 -> writeNext pops queued bus message and injects friend notes on turn start (Bug B!).
    finishTurn(stellaPid2, t7);
    serveAll();
    const auto queuedBusSend = lastSend(stellaPid2);
    CHECK(queuedBusSend.has_value());
    if (queuedBusSend) {
        CHECK(contains(queuedBusSend->prompt, "Subject: Queued work"));
        CHECK(contains(queuedBusSend->prompt, "Emma offline for credits; zero children running"));
    }
    const std::uint64_t t8 = img.drivers->supervisor(stella)->state().openTurn;
    finishTurn(stellaPid2, t8, "Queued work received.");
    serveAll();

    // 7. Harness sub-agent Wake between turns with childAgents > 0 delivers Emma's recovery update on turn start!
    sendHuman(emma, "recover again");
    const std::uint64_t emmaTurn4 = img.drivers->supervisor(emma)->state().openTurn;
    host.find(emmaPid)->out += encode(Text{emmaTurn4, "Online."}).line + encode(TextEnd{emmaTurn4}).line +
                               encode(Done{emmaTurn4, Outcome::Ok, std::nullopt, std::nullopt}).line;
    serveAll();
    CHECK(!img.drivers->supervisor(emma)->credits().out);
    host.find(stellaPid2)->out += encode(ChildAgents{1, {"bg-worker"}}).line +
                                  encode(Wake{"Sub-agents finished."}).line;
    serveAll();
    const auto bgWakeSend = lastSend(stellaPid2);
    CHECK(bgWakeSend.has_value());
    if (bgWakeSend) {
        // The notes alone: the driver gives this plain send what its wake held, so the wake's own words would give
        // the AI the same results twice (models/RpcWake.tla GivenOnce).
        CHECK(!contains(bgWakeSend->prompt, "Sub-agents finished."));
        CHECK(contains(bgWakeSend->prompt, "Emma is back online (has credits again)."));
    }
    const std::uint64_t t9 = img.drivers->supervisor(stella)->state().openTurn;
    // Also verify queued human prompt (ActionKind::Queue) while mid-turn receives offline push on turn start (Bug B).
    host.find(stellaPid2)->out += encode(ChildAgents{0}).line;
    {
        sync::Action q;
        q.num = ++num;
        q.kind = sync::ActionKind::Queue;
        q.session = stella;
        q.text = "queued follow-up prompt";
        CHECK(img.hub->apply(q, &why, "window"));
        serveAll();
    }
    sendHuman(emma, "limit again for queue test");
    const std::uint64_t emmaTurn5 = img.drivers->supervisor(emma)->state().openTurn;
    host.find(emmaPid)->out += encode(Error{"Out of credits", "Wait", emmaTurn5, ErrorCode::UsageLimit,
                                            nowMs / 1000 + 3600}).line +
                               encode(Done{emmaTurn5, Outcome::Error, std::nullopt, std::nullopt}).line;
    serveAll();
    finishTurn(stellaPid2, t9, "Wake handled.");
    serveAll();
    const auto queuedHumanSend = lastSend(stellaPid2);
    CHECK(queuedHumanSend.has_value());
    if (queuedHumanSend) {
        CHECK(contains(queuedHumanSend->prompt, "queued follow-up prompt"));
        CHECK(contains(queuedHumanSend->prompt, "Emma offline for credits; zero children running"));
    }

    // 8. Mid-turn progress while sub-agents keep the turn open clears OutOfCredits immediately in both Supervisor and
    //    Hub, and a single pipe chunk with Text followed by Error(UsageLimit) preserves causal order (`Out` wins).
    const std::string emmaAccount = img.store->find(emma)->info.account;
    CHECK(img.drivers->supervisor(emma)->credits().out && img.hub->state().find(emma)->credits.out);
    sendHuman(emma, "wake with subagents");
    const std::uint64_t emmaTurn6 = img.drivers->supervisor(emma)->state().openTurn;
    CHECK(emmaTurn6 != 0);
    host.find(emmaPid)->out += encode(Text{emmaTurn6, "Quota just reset!"}).line +
                               encode(ChildAgents{2, {"w1", "w2"}}).line;
    serveAll();
    CHECK(img.drivers->supervisor(emma)->state().openTurn == emmaTurn6);
    CHECK(!img.drivers->supervisor(emma)->credits().out);
    CHECK(!img.hub->state().find(emma)->credits.out);
    CHECK(img.hub->creditChecks().known(emmaAccount).verdict == sync::CreditVerdict::Available);

    // Finish emmaTurn6 cleanly, then send emmaTurn7 where FIRST Text (setting `answeredOn`) + UsageLimit + Done(Error)
    // arrive together in one single `serveAll()` pipe read — proving `Drivers::append` preserves causal order (`Out` wins).
    host.find(emmaPid)->out += encode(ChildAgents{0}).line +
                               encode(Done{emmaTurn6, Outcome::Ok, std::nullopt, std::nullopt}).line;
    serveAll();
    sendHuman(emma, "same-chunk text then limit");
    const std::uint64_t emmaTurn7 = img.drivers->supervisor(emma)->state().openTurn;
    CHECK(emmaTurn7 != 0);
    host.find(emmaPid)->out += encode(Text{emmaTurn7, "First step ok..."}).line +
                               encode(Error{"Out of credits", "Wait", emmaTurn7, ErrorCode::UsageLimit,
                                            nowMs / 1000 + 7200}).line +
                               encode(Done{emmaTurn7, Outcome::Error, std::nullopt, std::nullopt}).line;
    serveAll();
    CHECK(img.drivers->supervisor(emma)->credits().out);
    CHECK(img.hub->state().find(emma)->credits.out);
    CHECK(img.hub->creditChecks().known(emmaAccount).verdict == sync::CreditVerdict::Out);
}

int main(int argc, char** argv) {
    struct Group {
        const char* name;
        void (*run)();
    };
    const Group groups[] = {{"midturn", testMidturn}, {"refusals", testRefusals},
                            {"presentfirst", testPresentFirst}, {"relay", testRelay}, {"newconfig", testNewConfig},
                            {"stale_idle", testStaleIdle}, {"stale_working", testStaleWorking}, {"queued_goal", testQueuedGoal},
                            {"logout_waits_for_work", testLogoutWaitsForWork},
                            {"stale_kept_claude", testStaleKeptClaude}, {"stale_held", testStaleHeld},
                            {"pinned_claude", testPinnedClaude}, {"archived", testArchived},
                            {"loaded_held", testLoadedHeld},
                            {"version", testVersionFeatureAndRouting}, {"discord", testDiscordFeatureAndAsyncRouting},
                            {"availability", testCollaboratorAvailability}};
    bool ran = false;
    for (const Group& g : groups) {
        if (argc > 1 && std::strcmp(argv[1], g.name) != 0) continue;
        g.run();
        ran = true;
    }
    if (!ran) {
        std::fprintf(stderr, "drivers_swap_test: no group %s\n", argc > 1 ? argv[1] : "");
        return 2;
    }
    if (failures != 0) {
        std::fprintf(stderr, "drivers_swap_test: %d check(s) failed\n", failures);
        return 1;
    }
    std::printf("drivers_swap_test: ok\n");
    return 0;
}

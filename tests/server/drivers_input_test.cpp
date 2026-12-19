// A driver that stops reading its input (src/server/drivers.cpp flushInput): what the server has for it waits, up to
// Options::maxInput bytes; past that the driver is taken as broken, as one whose input pipe fails: what waits is dropped
// and its input closed, so a driver that never reads holds no more of the server's memory than that.
//
// In memory only: the store on store::MemFs, the driver a fake process behind Drivers::Host, the time a constant.

#include <errno.h>
#include <fcntl.h>
#include <unistd.h>

#include <algorithm>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <map>
#include <memory>
#include <string>
#include <string_view>
#include <vector>

#include "accounts/registry.h"
#include "driver/protocol.h"
#include "server/credits_book.h"
#include "server/drivers.h"
#include "server/durable.h"
#include "store/fs.h"
#include "sync/actions.h"
#include "sync/hub.h"
#include "sync/tab_sessions.h"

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

constexpr Millis kNow = 5000;
constexpr Millis kFar = 1000000000;

// One driver process in memory: what the server writes is taken until `stalled`, then refused as a full pipe; what a
// test puts in `out` is what the server reads.
class FakeHost : public Drivers::Host {
public:
    bool alive = true;
    bool inOpen = true;
    bool stalled = false;
    std::size_t taken = 0;  // bytes of input the driver read
    std::string in;         // what the driver read
    std::string out;

    pid_t spawn(const std::vector<std::string>& argv, int* in, int* outFd, std::string* why) override {
        if (argv.empty()) {
            *why = "no program";
            return -1;
        }
        *in = 10;
        *outFd = 11;
        return 100;
    }

    ssize_t write(int fd, const char* data, std::size_t size, int* err) override {
        if (fd != 10 || !alive || !inOpen) {
            *err = EPIPE;
            return -1;
        }
        if (stalled) {
            *err = EAGAIN;
            return -1;
        }
        taken += size;
        in.append(data, size);
        *err = 0;
        return static_cast<ssize_t>(size);
    }

    ssize_t read(int fd, char* data, std::size_t size, int* err) override {
        if (fd != 11) {
            *err = EBADF;
            return -1;
        }
        if (!out.empty()) {
            const std::size_t n = std::min(size, out.size());
            std::memcpy(data, out.data(), n);
            out.erase(0, n);
            *err = 0;
            return static_cast<ssize_t>(n);
        }
        if (alive) {
            *err = EAGAIN;
            return -1;
        }
        *err = 0;
        return 0;
    }

    void close(int fd) override {
        if (fd == 10) inOpen = false;
    }

    void killGroup(pid_t, int) override { alive = false; }
    bool exited(pid_t) override { return !alive; }
    std::string reap(pid_t) override { return "exited with status 0"; }
};

// A driver that asks the server something over and over and never reads the answers: past `maxInput` bytes of answers
// waiting, its input is closed. Under it, nothing is dropped.
void aDriverThatStopsReadingIsTakenAsBroken() {
    store::MemFs fs;
    FakeHost host;
    std::string why;
    DurableStore store;
    CHECK(store.open(fs, "/store", &why));
    Drivers::Options o;
    o.table = "/drivers";
    o.home = "/home";
    o.timing = Timing{kFar, kFar, kFar, kFar};
    o.clock = [] { return kNow; };
    o.machine = "box";
    o.host = &host;
    o.readTable = [](std::string* text, std::string*) {
        *text = "driver claude /fake/driver\nai ada claude /work\n";
        return true;
    };
    o.quiet = true;
    o.maxInput = 64 * 1024;
    Drivers drivers(store, std::move(o));
    sync::Hub hub(store, sync::Limits{}, &drivers);
    drivers.attach(hub);
    accounts::Registry reg;
    reg.ais.push_back(accounts::AI{"ada", {}, std::string()});
    hub.useAccounts(reg, nullptr);
    CHECK(drivers.start(kNow));
    bool changed = false;
    sync::Action ensure;
    ensure.num = 1;
    ensure.kind = sync::ActionKind::Ensure;
    ensure.aiName = "ada";
    CHECK(hub.apply(ensure, &why, "window"));
    CHECK(drivers.serve(kNow, &changed));
    const std::vector<sync::SessionId> ids = store.ids();
    CHECK(ids.size() == 1);
    if (ids.empty()) return;
    sync::Action send;
    send.num = 2;
    send.kind = sync::ActionKind::Send;
    send.session = ids[0];
    send.text = "first prompt";
    CHECK(hub.apply(send, &why, "window"));
    CHECK(drivers.serve(kNow, &changed));
    CHECK(drivers.pid(ids[0]) > 0);
    host.out += driver::encode(driver::Hello{1, "claude", {"limit"}}).line;
    host.out += driver::encode(driver::Credential{driver::Billing::Subscription, "max"}).line;
    CHECK(drivers.serve(kNow, &changed));
    const std::uint64_t turn = drivers.supervisor(ids[0])->state().openTurn;
    CHECK(turn != 0);
    CHECK(host.taken > 0);

    // The driver stops reading; it asks about the bus again and again. Each answer waits for it.
    host.stalled = true;
    const std::string query = driver::encode(driver::BusQuery{turn, std::string(32, 'a'), "status"}).line;
    const std::size_t answer = driver::encode(driver::BusResult{std::string(32, 'a'), {}, "Bus status unavailable."}).line.size();
    // Under the bound: everything waits, nothing is dropped.
    for (std::size_t i = 0; i < (32 * 1024) / answer; ++i) host.out += query;
    for (int round = 0; round < 64 && !host.out.empty(); ++round) CHECK(drivers.serve(kNow, &changed));
    CHECK(host.out.empty());
    CHECK(host.inOpen);
    // Past it: the driver's input is closed, as a pipe that fails.
    for (std::size_t i = 0; i < (64 * 1024) / answer; ++i) host.out += query;
    for (int round = 0; round < 64 && !host.out.empty(); ++round) CHECK(drivers.serve(kNow, &changed));
    CHECK(host.out.empty());
    CHECK(!host.inOpen);
}

// The harness's own name for the session (docs/driver-protocol.md `name`; Hub::harnessNamed; models/HarnessName.tla):
// a driver's name line, in a turn or with none open, becomes the session's harness name, cut as a label is, and its
// label while the person has not named it; a later one follows the harness's rename, an empty one clears it. Plant: drop
// Drivers' call of harnessNamed and the first check fails.
void aDriversNameIsTheSessions() {
    store::MemFs fs;
    FakeHost host;
    std::string why;
    DurableStore store;
    CHECK(store.open(fs, "/store", &why));
    Drivers::Options o;
    o.table = "/drivers";
    o.home = "/home";
    o.timing = Timing{kFar, kFar, kFar, kFar};
    o.clock = [] { return kNow; };
    o.machine = "box";
    o.host = &host;
    o.readTable = [](std::string* text, std::string*) {
        *text = "driver claude /fake/driver\nai ada claude /work\n";
        return true;
    };
    o.quiet = true;
    Drivers drivers(store, std::move(o));
    sync::Hub hub(store, sync::Limits{}, &drivers);
    drivers.attach(hub);
    accounts::Registry reg;
    reg.ais.push_back(accounts::AI{"ada", {}, std::string()});
    hub.useAccounts(reg, nullptr);
    CHECK(drivers.start(kNow));
    bool changed = false;
    sync::Action ensure;
    ensure.num = 1;
    ensure.kind = sync::ActionKind::Ensure;
    ensure.aiName = "ada";
    CHECK(hub.apply(ensure, &why, "window"));
    CHECK(drivers.serve(kNow, &changed));
    const std::vector<sync::SessionId> ids = store.ids();
    CHECK(ids.size() == 1);
    if (ids.empty()) return;
    sync::Action send;
    send.num = 2;
    send.kind = sync::ActionKind::Send;
    send.session = ids[0];
    send.text = "/info";
    CHECK(hub.apply(send, &why, "window"));
    CHECK(drivers.serve(kNow, &changed));
    send.num = 3;
    send.text = "Profile the physics step";
    CHECK(hub.apply(send, &why, "window"));
    CHECK(drivers.serve(kNow, &changed));
    CHECK(drivers.pid(ids[0]) > 0);
    host.out += driver::encode(driver::Hello{1, "claude", {"limit"}}).line;
    host.out += driver::encode(driver::Credential{driver::Billing::Subscription, "max"}).line;
    host.out += driver::encode(driver::Session{"abc-123"}).line;
    CHECK(drivers.serve(kNow, &changed));
    const auto info = [&] { return store.find(ids[0])->info; };
    const auto label = [&] {
        return sync::sessionLabel(*hub.state().find(ids[0]), sync::SessionWords{"new session", ""});
    };
    CHECK(info().harnessName.empty() && label() == "Profile the physics step");
    // In the turn: Claude's own title.
    changed = false;
    host.out += driver::encode(driver::SessionName{"Physics step profiling"}).line;
    CHECK(drivers.serve(kNow, &changed));
    CHECK(changed && info().harnessName == "Physics step profiling" && label() == "Physics step profiling");
    // The turn ends; then, with none open, a /rename: the name follows it, cut as a label is.
    const std::uint64_t turn = drivers.supervisor(ids[0])->state().openTurn;
    host.out += driver::encode(driver::Done{turn, driver::Outcome::Ok, std::nullopt, std::nullopt}).line;
    host.out += driver::encode(driver::SessionName{"  " + std::string(60, 'p') + "  "}).line;
    CHECK(drivers.serve(kNow, &changed));
    CHECK(info().harnessName == std::string(48, 'p') + "\u2026");
    // The same name again changes nothing; an empty one clears it, and the first prompt's name shows again.
    changed = false;
    host.out += driver::encode(driver::SessionName{"  " + std::string(60, 'p') + "  "}).line;
    CHECK(drivers.serve(kNow, &changed));
    CHECK(!changed);
    host.out += driver::encode(driver::SessionName{""}).line;
    CHECK(drivers.serve(kNow, &changed));
    CHECK(info().harnessName.empty() && label() == "Profile the physics step");
    CHECK(info().promptName == "Profile the physics step");
}


// ada's driver, on account one, has turn 1 open; then the account's usage limit with no reset time (rough edge 21:
// Antigravity's generic 429): the session is out of credits with none known. `wall` is the hub's clock.
struct OutWorld {
    store::MemFs fs;
    FakeHost host;
    std::string why;
    DurableStore store;
    std::unique_ptr<Drivers> drivers;
    std::unique_ptr<sync::Hub> hub;
    std::uint64_t wall = 1796090000000ull;
    bool changed = false;
    sync::SessionId id = 0;
    int num = 1;

    OutWorld() {
        CHECK(store.open(fs, "/store", &why));
        Drivers::Options o;
        o.table = "/drivers";
        o.home = "/home";
        o.timing = Timing{kFar, kFar, kFar, kFar};
        o.clock = [] { return kNow; };
        o.machine = "box";
        o.host = &host;
        o.readTable = [](std::string* text, std::string*) {
            *text = "driver claude /fake/driver\nai ada claude /work\n";
            return true;
        };
        o.quiet = true;
        drivers = std::make_unique<Drivers>(store, std::move(o));
        hub = std::make_unique<sync::Hub>(store, sync::Limits{}, drivers.get());
        drivers->attach(*hub);
        hub->goalsWith([this] { return wall; });
        hub->probeSignInWith([](const accounts::Account&) { return true; });
        accounts::Registry reg;
        reg.accounts.push_back(accounts::Account{"one", "claude"});
        reg.ais.push_back(accounts::AI{"ada", {"one"}, "one"});
        hub->useAccounts(reg, nullptr);
        hub->adoptDefaults();
        hub->reportSignedIn("one", true);
        CHECK(drivers->start(kNow));
        sync::Action ensure;
        ensure.num = num++;
        ensure.kind = sync::ActionKind::Ensure;
        ensure.aiName = "ada";
        CHECK(hub->apply(ensure, &why, "window"));
        CHECK(drivers->serve(kNow, &changed));
        CHECK(store.ids().size() == 1);
        if (store.ids().empty()) return;
        id = store.ids()[0];
        prompt("first prompt");
        host.out += driver::encode(driver::Hello{1, "claude", {"limit"}}).line;
        host.out += driver::encode(driver::Credential{driver::Billing::Subscription, "max"}).line;
        CHECK(drivers->serve(kNow, &changed));
        const std::uint64_t turn = open();
        CHECK(turn != 0);
        host.out += driver::encode(driver::Error{"usage limit reached", "wait", turn, driver::ErrorCode::UsageLimit,
                                                 std::nullopt}).line;
        host.out += driver::encode(driver::Done{turn, driver::Outcome::Error, std::nullopt, std::nullopt}).line;
        CHECK(drivers->serve(kNow, &changed));
        CHECK(credits().out && credits().resetAt == 0);
    }
    void prompt(const std::string& text) {
        sync::Action send;
        send.num = num++;
        send.kind = sync::ActionKind::Send;
        send.session = id;
        send.text = text;
        CHECK(hub->apply(send, &why, "window"));
        CHECK(drivers->serve(kNow, &changed));
    }
    std::uint64_t open() { return drivers->supervisor(id) ? drivers->supervisor(id)->state().openTurn : 0; }
    sync::Credits credits() { return hub->state().find(id)->credits; }
    std::size_t entries() { return store.find(id)->transcript.size(); }
};

// A nexus tool called from the open turn (here nexus_bus_status) is the model's answer: the credits are back in the
// hub before the call is answered, and the pass is told the hub changed (rough edge 21: an Antigravity turn shows the
// server nothing else). A call from a turn that is not open changes nothing. Plant: drop readSome's call of
// Supervisor::progressed, or its *changed, and a check fails.
void aNexusToolCallFromTheOpenTurnBringsTheCreditsBack() {
    OutWorld w;
    w.prompt("go on");   // the person's own prompt is never held: it is the check
    const Supervisor* sup = w.drivers->supervisor(w.id);
    CHECK(sup != nullptr);
    if (sup == nullptr) return;
    const std::uint64_t turn = w.open();
    CHECK(turn != 0);
    CHECK(sup->credits().out);
    // From a turn that is not the open one: nothing.
    w.host.out += driver::encode(driver::BusQuery{turn + 7, std::string(32, 'b'), "status"}).line;
    CHECK(w.drivers->serve(kNow, &w.changed));
    CHECK(sup->credits().out);
    // From the open turn: the credits are back, in the hub too, and the pass is told.
    w.changed = false;
    w.host.out += driver::encode(driver::BusQuery{turn, std::string(32, 'a'), "status"}).line;
    CHECK(w.drivers->serve(kNow, &w.changed));
    CHECK(!sup->credits().out && !w.credits().out && w.changed);
    CHECK(w.hub->creditChecks().known("one").verdict != sync::CreditVerdict::Out);
}

// A bus query (nexus_bus_status) is taken from the live session as a bus-send is (Supervisor::takesBusSend): the open
// turn, or the last one once it is done and the driver idle, so a background child of an AI whose turn has ended still
// reads and takes the board (rough edge re-3a0bfffc: every such call came back "Bus status unavailable."). Never from a
// turn the server never sent. Plant: the old check (Working and the open turn) and the query after the done is refused.
void aBusQueryAfterTheTurnEndedIsAnswered() {
    store::MemFs fs;
    FakeHost host;
    std::string why;
    DurableStore store;
    CHECK(store.open(fs, "/store", &why));
    Drivers::Options o;
    o.table = "/drivers";
    o.home = "/home";
    o.timing = Timing{kFar, kFar, kFar, kFar};
    o.clock = [] { return kNow; };
    o.machine = "box";
    o.host = &host;
    o.readTable = [](std::string* text, std::string*) {
        *text = "driver claude /fake/driver\nai ada claude /work\n";
        return true;
    };
    o.quiet = true;
    Drivers drivers(store, std::move(o));
    sync::Hub hub(store, sync::Limits{}, &drivers);
    drivers.attach(hub);
    accounts::Registry reg;
    reg.ais.push_back(accounts::AI{"ada", {}, std::string()});
    hub.useAccounts(reg, nullptr);
    hub.adoptDefaults();
    CHECK(drivers.start(kNow));
    bool changed = false;
    sync::Action ensure;
    ensure.num = 1;
    ensure.kind = sync::ActionKind::Ensure;
    ensure.aiName = "ada";
    CHECK(hub.apply(ensure, &why, "window"));
    CHECK(drivers.serve(kNow, &changed));
    const std::vector<sync::SessionId> ids = store.ids();
    CHECK(ids.size() == 1);
    if (ids.empty()) return;
    sync::Action send;
    send.num = 2;
    send.kind = sync::ActionKind::Send;
    send.session = ids[0];
    send.text = "start a background agent";
    CHECK(hub.apply(send, &why, "window"));
    CHECK(drivers.serve(kNow, &changed));
    host.out += driver::encode(driver::Hello{1, "claude", {"limit", "native-bus"}}).line;
    host.out += driver::encode(driver::Credential{driver::Billing::Subscription, "max"}).line;
    CHECK(drivers.serve(kNow, &changed));
    const std::uint64_t turn = drivers.supervisor(ids[0])->state().openTurn;
    CHECK(turn != 0);
    host.out += driver::encode(driver::Done{turn, driver::Outcome::Ok, std::nullopt, std::nullopt}).line;
    CHECK(drivers.serve(kNow, &changed));
    CHECK(drivers.supervisor(ids[0])->state().openTurn == 0);
    const auto answer = [&](std::uint64_t t, char nonce) {
        host.in.clear();
        host.out += driver::encode(driver::BusQuery{t, std::string(32, nonce), "board"}).line;
        CHECK(drivers.serve(kNow, &changed));
        return host.in;
    };
    const std::string unavailable = "Bus status unavailable.";
    // The turn is done: the child's query, naming it, is answered.
    const std::string idle = answer(turn, 'a');
    CHECK(idle.find(std::string(32, 'a')) != std::string::npos);
    CHECK(idle.find(unavailable) == std::string::npos);
    // A turn never sent is refused.
    const std::string other = answer(turn + 7, 'b');
    CHECK(other.find(unavailable) != std::string::npos);
}

// The credits book (Drivers::accountCreditsAvailable): an account's credits back is written to the book, and a write
// that fails is said once on stderr, as keepBook says its own; a failure is never silent. The book is read at the
// start, then its file is made a directory, so the rename over it fails. Plant: drop the else branch that says it, and
// the check fails. Real files, in the test's working directory only; the wall a constant.
void aCreditsBookThatCannotBeWrittenIsSaid() {
    namespace fs = std::filesystem;
    const fs::path dir = "drivers_input_test.credits";
    const std::string path = (dir / "credits").string();
    std::error_code ec;
    fs::remove_all(dir, ec);
    fs::create_directories(dir);
    constexpr std::uint64_t wall = 1000000000000;
    {
        CreditsBook book;
        book.out("acct-1", wall / 1000 + 3600);
        CHECK(saveCreditsBook(path, book));
    }
    store::MemFs memFs;
    FakeHost host;
    std::string why;
    DurableStore store;
    CHECK(store.open(memFs, "/store", &why));
    Drivers::Options o;
    o.table = "/drivers";
    o.home = "/home";
    o.timing = Timing{kFar, kFar, kFar, kFar};
    o.clock = [] { return kNow; };
    o.wall = [] { return wall; };
    o.creditsBook = path;
    o.machine = "box";
    o.host = &host;
    o.readTable = [](std::string* text, std::string*) {
        *text = "driver claude /fake/driver\nai ada claude /work\n";
        return true;
    };
    o.quiet = true;
    Drivers drivers(store, std::move(o));
    sync::Hub hub(store, sync::Limits{}, &drivers);
    drivers.attach(hub);
    accounts::Registry reg;
    reg.ais.push_back(accounts::AI{"ada", {}, std::string()});
    hub.useAccounts(reg, nullptr);
    CHECK(drivers.start(kNow));
    fs::remove(path);
    fs::create_directories(dir / "credits" / "in-the-way");
    const std::string said = (dir / "stderr").string();
    std::fflush(stderr);
    const int saved = ::dup(STDERR_FILENO);
    const int file = ::open(said.c_str(), O_WRONLY | O_CREAT | O_TRUNC, 0644);
    CHECK(saved >= 0 && file >= 0);
    if (saved < 0 || file < 0) return;
    ::dup2(file, STDERR_FILENO);
    ::close(file);
    CHECK(drivers.accountCreditsAvailable("acct-1", kNow));
    CHECK(drivers.accountCreditsAvailable("acct-1", kNow));     // nothing changed: nothing written, nothing said
    std::fflush(stderr);
    ::dup2(saved, STDERR_FILENO);
    ::close(saved);
    std::ifstream in(said);
    const std::string text((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
    const std::string line = "nexus-server: credits: cannot write " + path + ":";
    CHECK(text.find(line) != std::string::npos);
    CHECK(text.find(line) == text.rfind(line));
    fs::remove_all(dir, ec);
}

}  // namespace

int main() {
    aDriverThatStopsReadingIsTakenAsBroken();
    aDriversNameIsTheSessions();
    aNexusToolCallFromTheOpenTurnBringsTheCreditsBack();
    aCreditsBookThatCannotBeWrittenIsSaid();
    aBusQueryAfterTheTurnEndedIsAnswered();
    if (failures != 0) {
        std::fprintf(stderr, "drivers_input_test: %d check(s) failed\n", failures);
        return 1;
    }
    std::printf("drivers_input_test: a driver that stops reading its input is taken as broken past the bound; a "
                "driver's name line is the session's harness name; a nexus tool call from the open turn brings the "
                "credits back; a credits book that cannot be written is said; a bus query after the turn ended is answered\n");
    return 0;
}

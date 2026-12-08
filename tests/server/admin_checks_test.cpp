// Every admin check gives one answer (server/driver_table.h isAdmin): the driver's --no-sandbox and its limit, the seat
// nexus_bus_status who shows, the admin flag the mail and Bluesky tools' credential choice is given, an admin's start
// of another AI's driver (nexus_bus_status start), and check-ais (health::subjects). Each is asked of the same four
// sessions: an admin primary conversation (the drivers file's primary-admin), a sandboxed one (no line), ais.json's
// admin, and a plain AI; and of an admin primary that must not be one (an API-billed account, an account the files
// do not hold, a drivers file with an error). Plant: read admin from ais.json alone in any one check (the code before
// this test) and the admin primary's row fails.
//
// In memory only: the store on store::MemFs, the driver a fake process behind Drivers::Host, the time a constant; no
// sockets, no network, no files.

#include <errno.h>

#include <algorithm>
#include <cstdio>
#include <cstring>
#include <optional>
#include <string>
#include <string_view>
#include <variant>
#include <vector>

#include "accounts/registry.h"
#include "driver/protocol.h"
#include "model.h"
#include "server/ai_health.h"
#include "server/driver_table.h"
#include "server/drivers.h"
#include "server/durable.h"
#include "store/fs.h"
#include "sync/actions.h"
#include "sync/hub.h"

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

// One driver process in memory: what the server writes to it is kept in `in`; what a test puts in `out` is what the
// server reads. The command it was started with is `argv`.
class FakeHost : public Drivers::Host {
public:
    bool alive = true;
    std::vector<std::string> argv;
    std::string in;
    std::string out;

    pid_t spawn(const std::vector<std::string>& command, int* inFd, int* outFd, std::string* why) override {
        if (command.empty()) {
            *why = "no program";
            return -1;
        }
        argv = command;
        *inFd = 10;
        *outFd = 11;
        return 100;
    }
    ssize_t write(int fd, const char* data, std::size_t size, int* err) override {
        if (fd != 10 || !alive) {
            *err = EPIPE;
            return -1;
        }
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
    void close(int) override {}
    void killGroup(pid_t, int) override { alive = false; }
    bool exited(pid_t) override { return !alive; }
    std::string reap(pid_t) override { return "exited with status 0"; }

    // The answer the server wrote for the question with `nonce`: its receipt, else its error; nullopt when none came.
    std::optional<std::string> answer(const std::string& nonce) const {
        std::size_t at = 0;
        while (at < in.size()) {
            const std::size_t end = std::min(in.find('\n', at), in.size());
            const auto decoded = driver::decodeServerMessage(std::string_view(in).substr(at, end - at));
            if (decoded.message)
                if (const auto* r = std::get_if<driver::BusResult>(&*decoded.message); r && r->nonce == nonce)
                    return r->receipt.empty() ? r->error : r->receipt;
            at = end + 1;
        }
        return std::nullopt;
    }
};

// What each admin check answered for one session.
struct Seen {
    bool decided = false;                // isAdmin over the drivers file and the registry, asked directly
    bool drivers = false;                // Drivers::admin, the server's one call of it
    bool noSandbox = false;              // its driver started with --no-sandbox
    bool limited = false;                // its driver started with --limit cwd
    std::string seat;                    // who <name>'s seat line, as another AI asks it
    std::optional<bool> mail, bsky;      // the admin flag the mail and Bluesky calls were given
    std::string start;                   // nexus_bus_status start's answer
    std::optional<bool> health;          // check-ais's subject (ais.json's AIs only: the primary is not one)
};

const std::string kNonceMail(32, 'b'), kNonceBsky(32, 'c'), kNonceStart(32, 'd');

constexpr std::string_view kTable = "driver claude /fake/driver\n"
                                    "ai ada claude /work/ada\n"
                                    "ai bo claude /work/bo\n"
                                    "primary-driver claude /fake/driver\n"
                                    "primary claude main /work/installer\n";

// ada is ais.json's admin, bo a plain AI (limited, as every AI added), both on the subscription account main.
accounts::Registry registry() {
    accounts::Registry r;
    r.accounts.push_back({"main", "claude"});
    accounts::AI ada{"ada", {"main"}, "main"};
    ada.admin = true;
    ada.limit = false;
    accounts::AI bo{"bo", {"main"}, "main"};
    r.ais = {ada, bo};
    return r;
}

// Starts one session of `name` (an AI of ais.json, or kPrimaryChat) under the drivers file `table`, opens a turn, and
// asks every admin check of it.
Seen ask(const std::string& table, const accounts::Registry& reg, const std::string& name) {
    Seen seen;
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
    o.readTable = [table](std::string* text, std::string*) {
        *text = table;
        return true;
    };
    o.quiet = true;
    o.mail = [&](const std::string&, bool admin, const driver::MailCall& call)
        -> std::variant<driver::BusResult, std::function<driver::BusResult()>> {
        seen.mail = admin;
        return driver::BusResult{call.nonce, "mail", {}};
    };
    o.bsky = [&](const std::string&, bool admin, const driver::BskyCall& call)
        -> std::variant<driver::BusResult, std::function<driver::BusResult()>> {
        seen.bsky = admin;
        return driver::BusResult{call.nonce, "bsky", {}};
    };
    Drivers drivers(store, std::move(o));
    sync::Hub hub(store, sync::Limits{}, &drivers);
    drivers.attach(hub);
    hub.adminWith([&](const sync::SessionInfo& info) { return drivers.admin(info); });   // as the server does
    hub.useAccounts(reg, nullptr);
    hub.reportSignedIn("main", true);
    CHECK(drivers.start(kNow));
    bool changed = false;
    const DriverTable parsed = parseDriverTable(table, "/home");
    if (name == kPrimaryChat) {
        if (!parsed.primary) return seen;
        CHECK(hub.ensurePrimary(parsed.primary->session(), &why));
    } else {
        sync::Action ensure;
        ensure.num = 1;
        ensure.kind = sync::ActionKind::Ensure;
        ensure.aiName = name;
        CHECK(hub.apply(ensure, &why, "window"));
    }
    CHECK(drivers.serve(kNow, &changed));
    const std::vector<sync::SessionId> ids = store.ids();
    CHECK(ids.size() == 1);
    if (ids.size() != 1) return seen;
    const sync::SessionId id = ids[0];
    const sync::SessionInfo info = store.find(id)->info;
    seen.decided = isAdmin(parsed, &reg, info);
    seen.drivers = drivers.admin(info);

    sync::Action send;
    send.num = name == kPrimaryChat ? 1 : 2;   // the window's next action: the primary conversation took none
    send.kind = sync::ActionKind::Send;
    send.session = id;
    send.text = "first prompt";
    if (!hub.apply(send, &why, "window")) {
        std::fprintf(stderr, "%s: the prompt was refused: %s\n", name.c_str(), why.c_str());
        ++failures;
    }
    CHECK(drivers.serve(kNow, &changed));
    CHECK(drivers.pid(id) > 0);
    seen.noSandbox = std::find(host.argv.begin(), host.argv.end(), "--no-sandbox") != host.argv.end();
    seen.limited = std::find(host.argv.begin(), host.argv.end(), "--limit") != host.argv.end();
    host.out += driver::encode(driver::Hello{1, "claude", {"limit", "native-bus"}}).line;
    host.out += driver::encode(driver::Credential{driver::Billing::Subscription, "max"}).line;
    CHECK(drivers.serve(kNow, &changed));
    const std::uint64_t turn = drivers.supervisor(id)->state().openTurn;
    CHECK(turn != 0);

    host.out += driver::encode(driver::MailCall{turn, kNonceMail, "list"}).line;
    host.out += driver::encode(driver::BskyCall{turn, kNonceBsky, "timeline"}).line;
    host.out += driver::encode(driver::BusQuery{turn, kNonceStart, "start " + std::string(name == "bo" ? "ada" : "bo")}).line;
    for (int round = 0; round < 8 && !host.out.empty(); ++round) CHECK(drivers.serve(kNow, &changed));
    // Who, as another AI asks it (the primary conversation is on no bus of its own: Hub::busStatus answers an AI of
    // ais.json only), of a session of its own.
    sync::Action other;
    other.num = send.num + 1;
    other.kind = sync::ActionKind::Ensure;
    other.aiName = name == "bo" ? "ada" : "bo";
    CHECK(hub.apply(other, &why, "window"));
    sync::SessionId asker = 0;
    for (const sync::SessionId each : store.ids())
        if (each != id) asker = each;
    CHECK(asker != 0);
    const std::string who = hub.busStatus(asker, "who " + name);
    const std::string seatHead = name + "\tseat\t";
    if (const auto at = who.find(seatHead); at != std::string::npos)
        seen.seat = who.substr(at + seatHead.size(), who.find('\n', at) - at - seatHead.size());
    else
        std::fprintf(stderr, "no seat line for %s in:\n%s\n", name.c_str(), who.c_str());
    CHECK(host.answer(kNonceMail) == std::optional<std::string>("mail"));
    CHECK(host.answer(kNonceBsky) == std::optional<std::string>("bsky"));
    seen.start = host.answer(kNonceStart).value_or("(no answer)");

    if (name != kPrimaryChat) {
        health::World world;
        world.registry = &reg;
        world.table = parsed;
        world.tablePath = "/drivers";
        world.signedIn = {"main"};
        world.machine = "box";
        world.home = "/home";
        for (const health::Subject& s : health::subjects(world))
            if (s.name == name) seen.health = s.admin;
    }
    return seen;
}

constexpr std::string_view kOnlyAdmin = "Only an AI with fleet admin";

// Every check agrees with `admin`.
void agrees(const Seen& seen, bool admin, const char* what) {
    const auto fail = [&](const char* check) {
        std::fprintf(stderr, "%s: %s does not say %s\n", what, check, admin ? "admin" : "not admin");
        ++failures;
    };
    if (seen.decided != admin) fail("isAdmin");
    if (seen.drivers != admin) fail("Drivers::admin");
    if (seen.noSandbox != admin) fail("--no-sandbox");
    if (seen.limited == admin) fail("--limit cwd");
    if (seen.seat != (admin ? "admin" : "limited")) fail("who's seat");
    if (seen.mail != admin) fail("the mail call's admin");
    if (seen.bsky != admin) fail("the Bluesky call's admin");
    if ((seen.start.find(kOnlyAdmin) == std::string::npos) != admin) fail("nexus_bus_status start");
    if (seen.health && *seen.health != admin) fail("check-ais");
}

void adminPrimary() {
    agrees(ask(std::string(kTable) + "primary-admin\n", registry(), kPrimaryChat), true, "admin primary");
}

void sandboxedPrimary() {
    agrees(ask(std::string(kTable), registry(), kPrimaryChat), false, "sandboxed primary");
}

void aisAdmin() {
    // Beside a sandboxed primary and an admin one alike: the primary's line is the primary's alone.
    agrees(ask(std::string(kTable), registry(), "ada"), true, "ais.json admin");
    agrees(ask(std::string(kTable) + "primary-admin\n", registry(), "ada"), true, "ais.json admin beside an admin primary");
}

void plainAI() {
    agrees(ask(std::string(kTable), registry(), "bo"), false, "plain AI");
    agrees(ask(std::string(kTable) + "primary-admin\n", registry(), "bo"), false, "plain AI beside an admin primary");
}

// The exclusions #1149 applies, in every check: a primary-admin line on an API-billed account, or in a drivers file
// with an error, is no admin. (An account the files do not hold makes no primary conversation at all: Hub::ensurePrimary
// refuses it, and isAdmin says no: setup_unit_admin.)
void excludedPrimary() {
    // An API-billed account makes no primary conversation either (Hub::ensurePrimary takes a subscription only), so
    // isAdmin is asked directly, as a drivers file the person edited later would be read.
    const accounts::Registry held = registry();
    accounts::Registry api = held;
    api.accounts.front().billing = accounts::Billing::Api;
    const DriverTable table = parseDriverTable(std::string(kTable) + "primary-admin\n", "/home");
    CHECK(table.primary && table.errors.empty());
    if (!table.primary) return;
    CHECK(isAdmin(table, &held, table.primary->session()));
    CHECK(!isAdmin(table, &api, table.primary->session()));
    accounts::Registry unknown = held;
    unknown.accounts.clear();
    CHECK(!isAdmin(table, &unknown, table.primary->session()));
    CHECK(!isAdmin(table, nullptr, table.primary->session()));
    // A drivers file with an error: the primary conversation does not start at all (its driver needs a table that
    // reads), and every check says not admin.
    const DriverTable broken = parseDriverTable(std::string(kTable) + "primary-admin\nnonsense\n", "/home");
    CHECK(!broken.errors.empty() && !isAdmin(broken, &held, table.primary->session()));
    // ais.json's half is accounts::adminFor exactly: never on an API-billed account or one the files do not hold.
    const sync::SessionInfo ada{"ada", "claude", "main", {}, {}};
    CHECK(isAdmin(table, &held, ada) && !isAdmin(table, &api, ada) && !isAdmin(table, &unknown, ada));
    CHECK(!isAdmin(table, &held, sync::SessionInfo{"bo", "claude", "main", {}, {}}));
}

}  // namespace

int main(int argc, char** argv) {
    struct Case {
        const char* name;
        void (*run)();
    };
    const Case cases[] = {{"admin_primary", adminPrimary}, {"sandboxed_primary", sandboxedPrimary},
                          {"ais_admin", aisAdmin}, {"plain_ai", plainAI}, {"excluded_primary", excludedPrimary}};
    for (const Case& c : cases)
        if (argc < 2 || std::string_view(argv[1]) == c.name) c.run();
    if (failures != 0) {
        std::fprintf(stderr, "%d check(s) failed\n", failures);
        return 1;
    }
    std::puts("admin checks: ok");
    return 0;
}

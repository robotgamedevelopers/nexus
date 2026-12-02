// Exercise sender decisions and per-profile refreshes without starting a registry, hook or provider.
#include "server/bus_grants.h"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdio>
#include <future>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

using namespace std::chrono_literals;
using namespace nexus;
using namespace nexus::server;

namespace {
#define CHECK(test) do { if (!(test)) { std::fprintf(stderr, "line %d: %s\n", __LINE__, #test); return 1; } } while (false)

const std::string header = "nexus-bus-roster-v1\n";
// sprinter is an AI the registry lists with no bus listener of its own.
const std::string owners = "review\tcodex\t127.0.0.1:6379\nauthor\tclaude\t127.0.0.1:6379\nsprinter\tcodex\t\n";

CommandResult success(const std::string& output) {
    return CommandResult{CommandResult::End::Exited, 0, output, {}};
}
} // namespace

int main() {
    DriverTable table;
    table.drivers["codex"] = {"/policy", "-I", "-m", "nexus_policy", "ai-driver", "/profile",
                              "{ai}", "{harness}", "/driver"};
    table.ais["review"] = {"codex", "/working"};
    table.ais["author"] = {"codex", "/work"};  // its registry harness does not match this driver
    table.ais["sprinter"] = {"codex", "/sprint-work"};
    // The one program's launcher (docs/launcher.md) reads the same roster: by the name nexus-server, and by the name
    // nexus with the server word, under a wrapper.
    table.drivers["claude"] = {"/install/nexus-server", "launch", "ai-driver", "/profile", "{ai}", "{harness}", "/driver"};
    table.ais["admin"] = {"claude", "/admin"};
    table.drivers["muse"] = {"/wrap/with-push-guard", "/install/nexus", "server", "launch", "ai-driver", "/other",
                             "{ai}", "{harness}", "/driver"};
    table.ais["writer"] = {"muse", "/other-work"};
    // Wrappers (a GitHub login, then the push guard) run the launcher; its AI's inbox is still the server's.
    table.drivers["guarded"] = table.drivers["codex"];
    table.drivers["guarded"].insert(table.drivers["guarded"].begin(), "/push-guard/with-push-guard");
    table.drivers["guarded"].insert(table.drivers["guarded"].begin(), "/recovery/with-rowan-github");
    table.ais["guard"] = {"guarded", "/guarded-work"};

    enum Revision { Initial, HeldOld, Updated, Legacy, Invalid };
    std::atomic<Revision> revision{Initial};
    std::atomic<bool> oldQueryCaptured{false};
    std::promise<void> releaseOld;
    const auto gate = releaseOld.get_future().share();
    BusGrants subscriptions([&](const Command& command, int timeout) {
        auto args = command.arguments;
        // Each launcher's own words before its command: the Python reference's, and the one program's by either name.
        const std::vector<std::string> python = {"-I", "-m", "nexus_policy"};
        if (command.program == "/policy" && args.size() >= 3 && std::equal(python.begin(), python.end(), args.begin()))
            args.erase(args.begin(), args.begin() + 3);
        else if (command.program == "/install/nexus-server" && !args.empty() && args[0] == "launch")
            args.erase(args.begin());
        else if (command.program == "/install/nexus" && args.size() >= 2 && args[0] == "server" && args[1] == "launch")
            args.erase(args.begin(), args.begin() + 2);
        else
            return CommandResult{};
        if (args.size() != 3 || args[2] != "--startup-policy" || args[0] != "bus-roster" || timeout <= 0)
            return CommandResult{};
        if (args[1] == "/other") return success(header + "writer\tmuse\t127.0.0.1:6380\nlocal-only\tmuse\t\n");
        if (args[1] != "/profile") return CommandResult{};
        switch (revision.load()) {
            case HeldOld:
                oldQueryCaptured = true;
                if (gate.wait_for(3s) != std::future_status::ready) return CommandResult{};
                [[fallthrough]];
            case Initial: return success(header + owners + "former\tmuse\t\nguard\tguarded\t127.0.0.1:6381\n");
            case Updated: return success(header + owners + "admin\tclaude\t\tno-sandbox\nnew-peer\tclaude\t\n");
            case Legacy: return success(owners);
            case Invalid: return success(header + owners + "extra\tclaude\t192.0.2.1:6379\n");
        }
        return CommandResult{};
    });
    std::string sprintBus;  // what the server passes: the sprint's Redis with prefixed names, nothing with bare
    const auto until = [&](std::int64_t now, auto done) {
        const auto deadline = std::chrono::steady_clock::now() + 2s;
        do {
            subscriptions.refresh(table, now, sprintBus);
            if (done()) return true;
            std::this_thread::sleep_for(1ms);
        } while (std::chrono::steady_clock::now() < deadline);
        return false;
    };

    const auto decision = [&](std::int64_t now, const char* inbox, const char* id, const char* peer, BusPeer expected) {
        auto answer = BusPeer::Pending;
        const bool settled = until(now, [&] {
            answer = subscriptions.sender(inbox, id, peer);
            return answer != BusPeer::Pending;
        });
        return settled && answer == expected;
    };

    CHECK(subscriptions.knownSenders().empty());
    CHECK(until(1, [&] { return subscriptions.addresses().size() == 3; }));
    CHECK(subscriptions.addresses().at("guard") == "127.0.0.1:6381");
    CHECK(subscriptions.addresses().at("review") == "127.0.0.1:6379");
    CHECK(subscriptions.addresses().at("writer") == "127.0.0.1:6380");
    CHECK(!subscriptions.addresses().contains("author"));
    CHECK(subscriptions.knownSenders().at("review").contains("former"));
    CHECK(!subscriptions.knownSenders().at("review").contains("local-only"));
    CHECK(subscriptions.knownSenders().at("writer").contains("local-only"));
    CHECK(!subscriptions.knownSenders().at("writer").contains("former"));

    // A sender registered after the periodic lookup started must survive both the cached negative
    // and the in-flight negative. Only a successful lookup started for this delivery can classify it.
    revision = HeldOld;
    CHECK(until(31000, [&] { return oldQueryCaptured.load(); }));
    CHECK(subscriptions.sender("review", "200-0", "new-peer") == BusPeer::Pending);
    revision = Updated;
    releaseOld.set_value();
    CHECK(decision(31001, "review", "200-0", "new-peer", BusPeer::AI));
    CHECK(!subscriptions.addresses().contains("new-peer"));  // enabled in nova-config, no local inbox or driver
    CHECK(subscriptions.knownSenders().at("review").contains("new-peer"));
    CHECK(!subscriptions.knownSenders().at("review").contains("former"));

    CHECK(subscriptions.sender("review", "201-0", "local-only") == BusPeer::Pending);
    CHECK(decision(31002, "review", "201-0", "local-only", BusPeer::Other));
    CHECK(subscriptions.sender("writer", "201-0", "local-only") == BusPeer::Pending);
    CHECK(decision(31003, "writer", "201-0", "local-only", BusPeer::AI));

    // An outdated policy returning grants alone cannot establish that a sender is unknown. Ignore
    // the entire response on parse failure and keep the last confirmed roster for history.
    revision = Legacy;
    CHECK(subscriptions.sender("review", "202-0", "new-peer") == BusPeer::Pending);
    CHECK(until(31004, [&] { return !subscriptions.problem().empty(); }));
    CHECK(!subscriptions.addresses().contains("review"));
    CHECK(subscriptions.knownSenders().at("review").contains("new-peer"));
    CHECK(subscriptions.sender("review", "202-0", "new-peer") == BusPeer::Pending);
    revision = Updated;
    CHECK(decision(37000, "review", "202-0", "new-peer", BusPeer::AI));
    CHECK(subscriptions.problem().empty());

    revision = Invalid;
    CHECK(subscriptions.sender("review", "203-0", "extra") == BusPeer::Pending);
    CHECK(until(37001, [&] { return !subscriptions.problem().empty(); }));
    CHECK(!subscriptions.addresses().contains("review"));
    CHECK(!subscriptions.knownSenders().at("review").contains("extra"));
    CHECK(subscriptions.sender("review", "203-0", "extra") == BusPeer::Pending);
    revision = Updated;
    CHECK(decision(43000, "review", "203-0", "extra", BusPeer::Other));

    // A peer removed since the last successful snapshot must not pass on its old membership.
    revision = Initial;
    CHECK(subscriptions.sender("review", "204-0", "new-peer") == BusPeer::Pending);
    CHECK(decision(43001, "review", "204-0", "new-peer", BusPeer::Other));
    CHECK(!subscriptions.addresses().contains("sprinter"));  // bare names: an inbox is only its own listener's

    // With prefixed names the server passes the sprint's Redis (BUS-10): an AI its roster lists with no bus listener of
    // its own is given it, so that its hook, nexus/<name>, makes it present for nova-sprint. Not the admin (no sandbox),
    // not an AI whose registry harness is not its driver's, not a roster name with no AI here; and never an address off
    // this machine's loopback, which the problem names.
    revision = Updated;
    sprintBus = "127.0.0.1:6390";
    CHECK(until(80000, [&] { return subscriptions.knownSenders().at("review").contains("admin"); }));
    CHECK(subscriptions.addresses().at("sprinter") == "127.0.0.1:6390");
    CHECK(subscriptions.addresses().at("review") == "127.0.0.1:6379");
    CHECK(!subscriptions.addresses().contains("admin"));
    CHECK(!subscriptions.addresses().contains("author"));
    CHECK(!subscriptions.addresses().contains("new-peer"));
    CHECK(subscriptions.problem().empty());
    CHECK(decision(80001, "sprinter", "205-0", "review", BusPeer::AI));
    CHECK(decision(80002, "sprinter", "206-0", "local-only", BusPeer::Other));
    sprintBus = "192.0.2.1:6379";
    subscriptions.refresh(table, 80003, sprintBus);
    CHECK(!subscriptions.addresses().contains("sprinter"));
    CHECK(subscriptions.problem().find("NOVA_BUS_REDIS 192.0.2.1:6379") != std::string::npos);
    sprintBus.clear();
    subscriptions.refresh(table, 80004, sprintBus);
    CHECK(!subscriptions.addresses().contains("sprinter") && subscriptions.problem().empty());

    // Changing a fork's launcher must release inboxes that the fixed launcher arguments no longer cover.
    table.drivers.at("codex")[6] = "author";
    subscriptions.refresh(table, 80005);
    CHECK(!subscriptions.addresses().contains("review"));
    table.drivers.clear();
    subscriptions.refresh(table, 80006);
    CHECK(subscriptions.addresses().empty());
    CHECK(subscriptions.knownSenders().empty());

    // Every form the program starts its own launcher from (launch_mode.h launcherWords) is asked for the roster through
    // that form, and a line the program would not start as the launcher is never asked: `/x/nexus launch` is the window
    // (and the roster asked of it would open one), `nexus-server server server launch` is the server's usage.
    {
        const std::string mac = "/Applications/Nexus.app/Contents/MacOS/Nexus";
        struct Form {
            std::string ai;
            std::vector<std::string> launcher;
            bool asked;
        };
        const std::vector<Form> forms = {
            {"plain", {"/i/nexus-server", "launch"}, true},
            {"word", {"/i/nexus-server", "server", "launch"}, true},
            {"named", {"/i/nexus", "server", "launch"}, true},
            {"app", {mac, "server", "launch"}, true},
            {"twice", {mac, "server", "server", "launch"}, true},
            {"wrapped", {"/w/with-push-guard", mac, "server", "launch"}, true},
            {"window", {"/i/nexus", "launch"}, false},
            {"thrice", {"/i/nexus-server", "server", "server", "launch"}, false},
            {"helper", {"/i/nexus-signin-open", "server", "launch"}, false},
        };
        std::mutex lock;
        std::vector<std::vector<std::string>> asked;
        std::string roster = header;
        DriverTable t;
        int port = 6400;
        for (const Form& f : forms) {
            t.drivers["h-" + f.ai] = f.launcher;
            for (const char* w : {"ai-driver", "/profile", "{ai}", "{harness}", "/driver"}) t.drivers["h-" + f.ai].push_back(w);
            t.ais[f.ai] = {"h-" + f.ai, "/work-" + f.ai};
            roster += f.ai + "\th-" + f.ai + "\t127.0.0.1:" + std::to_string(port++) + "\n";
        }
        BusGrants grants([&](const Command& command, int) {
            std::vector<std::string> q{command.program};
            q.insert(q.end(), command.arguments.begin(), command.arguments.end());
            const std::lock_guard<std::mutex> held(lock);
            asked.push_back(q);
            return success(roster);
        });
        const auto deadline = std::chrono::steady_clock::now() + 2s;
        const auto allAnswered = [&] {
            for (const Form& f : forms)
                if (f.asked && !grants.addresses().contains(f.ai)) return false;
            return true;
        };
        do {
            grants.refresh(t, 90000);
            if (allAnswered()) break;
            std::this_thread::sleep_for(1ms);
        } while (std::chrono::steady_clock::now() < deadline);
        CHECK(allAnswered());
        const std::lock_guard<std::mutex> held(lock);
        for (const Form& f : forms) {
            // The launcher's own words (the wrapper's not among them), then the roster's command.
            std::vector<std::string> want(f.launcher.begin() + (f.ai == "wrapped" ? 1 : 0), f.launcher.end());
            want.push_back("bus-roster");
            want.push_back("/profile");
            want.push_back("--startup-policy");
            const bool found = std::find(asked.begin(), asked.end(), want) != asked.end();
            if (found != f.asked) std::fprintf(stderr, "form %s: asked %d, wanted %d\n", f.ai.c_str(), found, f.asked);
            CHECK(found == f.asked);
            CHECK(grants.addresses().contains(f.ai) == f.asked);
        }
        for (const auto& q : asked) CHECK(q.size() >= 4 && q[q.size() - 3] == "bus-roster");
    }
    std::puts("server bus recipient grants, sender rosters, freshness, isolation and the sprint's Redis passed");
    return 0;
}

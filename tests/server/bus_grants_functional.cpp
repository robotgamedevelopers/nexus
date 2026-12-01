// Exercise sender decisions and per-profile refreshes without starting a registry, hook or provider.
#include "server/bus_grants.h"

#include <atomic>
#include <chrono>
#include <cstdio>
#include <future>
#include <string>
#include <thread>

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
    table.drivers["claude"] = table.drivers["codex"];
    table.ais["admin"] = {"claude", "/admin"};
    table.drivers["muse"] = table.drivers["codex"];
    table.drivers["muse"][5] = "/other";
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
        const auto& args = command.arguments;
        if (command.program != "/policy" || args.size() != 6 || args[5] != "--startup-policy" || args[0] != "-I" || args[1] != "-m" ||
                args[2] != "nexus_policy" || args[3] != "bus-roster" || timeout <= 0)
            return CommandResult{};
        if (args[4] == "/other") return success(header + "writer\tmuse\t127.0.0.1:6380\nlocal-only\tmuse\t\n");
        if (args[4] != "/profile") return CommandResult{};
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

    // An AI's inbox follows its chosen driver line (ai-driver), never its harness's own: moved to a line that is not the
    // launcher, it is released; a choice that does not read holds none; moved back, it is the launcher's again.
    revision = Initial;
    table.drivers["codex:direct"] = {"/direct", "{ai}"};
    table.choices["review"] = "codex:direct";
    CHECK(until(120000, [&] {
        return !subscriptions.addresses().contains("review") && subscriptions.addresses().contains("guard");
    }));
    table.choices.erase("review");
    table.choiceProblems["review"] = "line 9: an ai-driver line is `ai-driver <ai> <harness>[:<name>]`";
    subscriptions.refresh(table, 120001);
    CHECK(!subscriptions.addresses().contains("review"));
    table.choiceProblems.clear();
    CHECK(until(160000, [&] { return subscriptions.addresses().contains("review"); }));
    // And an AI whose harness's own line is not the launcher routes through the chosen one that is.
    table.drivers["muse:roster"] = table.drivers["muse"];
    table.drivers["muse"] = {"/plain", "{ai}"};
    subscriptions.refresh(table, 160001);
    CHECK(!subscriptions.addresses().contains("writer"));
    table.choices["writer"] = "muse:roster";
    CHECK(until(200000, [&] { return subscriptions.addresses().contains("writer"); }));
    table.drivers["muse"] = table.drivers["muse:roster"];
    table.drivers.erase("muse:roster");
    table.choices.clear();

    // Changing a fork's launcher must release inboxes that the fixed launcher arguments no longer cover.
    table.drivers.at("codex")[6] = "author";
    subscriptions.refresh(table, 80005);
    CHECK(!subscriptions.addresses().contains("review"));
    table.drivers.clear();
    subscriptions.refresh(table, 80006);
    CHECK(subscriptions.addresses().empty());
    CHECK(subscriptions.knownSenders().empty());
    std::puts("server bus recipient grants, sender rosters, freshness, isolation and the sprint's Redis passed");
    return 0;
}

// Each AI's outside bus address and the sender wait from the registry's bus roster (app/bus/bus_grants.h), as v1.0.80
// tests/server/bus_grants_functional.cpp states them, with a fake query: no programs, no time, no sockets.
#include "bus_grants.h"

#include <cstdio>
#include <map>
#include <string>
#include <vector>

namespace {

using namespace nexus::app::bus;

int g_checks = 0;
int g_failed = 0;

void check(bool cond, const char* what, int line) {
    ++g_checks;
    if (!cond) {
        ++g_failed;
        std::fprintf(stderr, "CHECK FAILED line %d: %s\n", line, what);
    }
}
#define CHECK(c) check((c), #c, __LINE__)

const std::string kHeader(kBusRosterHeader);
// sprinter is an AI the registry lists with no bus listener of its own.
const std::string kOwners = "review\tcodex\t127.0.0.1:6379\nauthor\tclaude\t127.0.0.1:6379\nsprinter\tcodex\t\n";
const std::string kInitial = kHeader + kOwners + "former\tmuse\t\n";
const std::string kUpdated = kHeader + kOwners + "admin\tclaude\t\tno-sandbox\nnew-peer\tclaude\t\n";

// The fake query: refresh's submit records each ticket; the test ends it.
struct FakeQuery {
    std::vector<std::uint64_t> tickets;
    bool refuse = false;
    BusGrants::Submit submit() {
        return [this](std::uint64_t ticket, std::string& why) {
            if (refuse) {
                why = "no worker";
                return false;
            }
            tickets.push_back(ticket);
            return true;
        };
    }
};

BusRosterQueryEnd roster(const std::string& text) {
    BusRosterQueryEnd end;
    end.launched = true;
    end.exit_code = 0;
    end.out = text;
    return end;
}

bool parses(const std::string& text) {
    BusRoster r;
    return parse_bus_roster(text, r);
}

void parse_refusals() {
    BusRoster r;
    CHECK(parse_bus_roster(kHeader, r) && r.empty());
    CHECK(parse_bus_roster(kUpdated, r) && r.size() == 5);
    CHECK(r.at("admin").no_sandbox && r.at("admin").address.empty() && r.at("admin").harness == "claude");
    CHECK(!r.at("review").no_sandbox && r.at("review").address == "127.0.0.1:6379");
    CHECK(parses(kHeader + "a\tb\t\tsandbox\n"));
    CHECK(parses(kHeader + "a\tregistry.id:x/y-z\t127.0.0.1:65535\n"));
    // The old grant-only output, with no header, says nothing of who is absent: refused whole.
    CHECK(!parses(kOwners));
    CHECK(!parses("nexus-bus-roster-v2\n"));
    CHECK(!parses(kHeader + "a\tcodex\t127.0.0.1:6379"));           // no newline at the end
    CHECK(!parses(kHeader + "a\tcodex\n"));                        // one tab
    CHECK(!parses(kHeader + "a\tcodex\t\tmaybe\n"));               // mode
    CHECK(!parses(kHeader + "a\tcodex\t192.0.2.1:6379\n"));        // off this machine
    CHECK(!parses(kHeader + "a\tcodex\t127.0.0.1:0\n"));
    CHECK(!parses(kHeader + "a\tcodex\t127.0.0.1:06379\n"));
    CHECK(!parses(kHeader + "a\tcodex\t127.0.0.1:65536\n"));
    CHECK(!parses(kHeader + "a\tcodex\t127.0.0.1:\n"));
    CHECK(!parses(kHeader + "a\tcodex\tlocalhost:6379\n"));
    CHECK(!parses(kHeader + "a/b\tcodex\t\n"));                    // not a bus name
    CHECK(!parses(kHeader + "\tcodex\t\n"));
    CHECK(!parses(kHeader + std::string(129, 'a') + "\tcodex\t\n"));
    CHECK(parses(kHeader + std::string(128, 'a') + "\tcodex\t\n"));
    CHECK(!parses(kHeader + "a\t\t\n"));                           // no harness
    CHECK(!parses(kHeader + "a\tco dex\t\n"));
    CHECK(!parses(kHeader + "a\t" + std::string(129, 'h') + "\t\n"));
    CHECK(!parses(kHeader + "a\tcodex\t\na\tclaude\t\n"));         // a name twice
    // v1's bound: 1 MiB, the header and lines included.
    std::string big = kHeader;
    int n = 0;
    while (big.size() < kBusRosterMaxBytes) big += "ai" + std::to_string(n++) + "\tcodex\t\n";
    // Trim whole lines until a padded last line makes it exactly 1 MiB.
    while (big.size() + 9 > kBusRosterMaxBytes) big.erase(big.rfind('\n', big.size() - 2) + 1);
    big += std::string(kBusRosterMaxBytes - big.size() - 8, 'p') + "\tcodex\t\n";
    CHECK(big.size() == kBusRosterMaxBytes && parses(big));
    CHECK(!parses(big + "z\tcodex\t\n"));
    // Refused leaves out untouched.
    BusRoster kept;
    CHECK(parse_bus_roster(kHeader + "x\tcodex\t\n", kept));
    CHECK(!parse_bus_roster(kHeader + "y\tcodex\t9\n", kept) && kept.count("x") == 1 && kept.size() == 1);
}

void endpoints() {
    CHECK(loopback_bus_endpoint("127.0.0.1:1"));
    CHECK(loopback_bus_endpoint("127.0.0.1:65535"));
    CHECK(!loopback_bus_endpoint("127.0.0.1:65536"));
    CHECK(!loopback_bus_endpoint("127.0.0.1:+1"));
    CHECK(!loopback_bus_endpoint("127.0.0.1:1 "));
    CHECK(!loopback_bus_endpoint("127.0.0.2:1"));
    CHECK(!loopback_bus_endpoint(""));
}

// v1 bus_grants_functional: addresses, freshness, isolation and the sprint's Redis.
void grants_as_v1() {
    FakeQuery q;
    BusGrants g(q.submit());
    std::map<std::string, std::string> local{{"review", "codex"},
                                             {"author", "codex"},  // the registry runs it under another harness
                                             {"sprinter", "codex"},
                                             {"admin", "claude"}};
    CHECK(g.known_senders().empty() && g.addresses().empty());

    // Before the first roster every AI's lookup says so, and nothing is decided.
    g.refresh(local, 1);
    CHECK(q.tickets.size() == 1 && q.tickets.back() == 1);
    CHECK(g.lookup_problems().size() == 4);
    CHECK(g.lookup_problems().at("review").kind == BusGrantsProblemKind::RosterNotLoaded);
    CHECK(g.problem().empty());
    CHECK(g.sender("review", "100-0", "former") == BusPeer::Pending);
    CHECK(g.inspect("review").delivery_id.empty());  // no address yet: nothing recorded

    CHECK(g.complete(1, roster(kInitial), 1));
    CHECK(g.lookup_problems().empty() && g.problem().empty());
    CHECK(g.addresses().size() == 1 && g.addresses().at("review") == "127.0.0.1:6379");
    CHECK(g.addresses().count("author") == 0);
    CHECK(g.addresses().count("sprinter") == 0);  // bare names: an inbox is only its own listener's
    CHECK(g.addresses().count("admin") == 0);     // not on this roster
    CHECK(g.known_senders().count("former") == 1);
    CHECK(!g.complete(1, roster(kInitial), 2));   // a ticket not in flight changes nothing

    // Not due before 30 s, due at 30 s.
    g.refresh(local, 30000);
    CHECK(q.tickets.size() == 1);
    g.refresh(local, 30001);
    CHECK(q.tickets.size() == 2 && g.inspect("review").in_flight == 2);

    // A sender registered after the periodic lookup started must survive the in-flight negative. Only a successful
    // lookup started for this delivery can classify it.
    CHECK(g.sender("review", "200-0", "new-peer") == BusPeer::Pending);
    CHECK(g.inspect("review").delivery_required == 3);
    CHECK(g.complete(2, roster(kInitial), 30002));
    CHECK(g.sender("review", "200-0", "new-peer") == BusPeer::Pending);
    // The waiting delivery starts the next lookup at once, not 30 s later.
    g.refresh(local, 30003);
    CHECK(q.tickets.size() == 3);
    CHECK(g.complete(3, roster(kUpdated), 30004));
    CHECK(g.sender("review", "200-0", "new-peer") == BusPeer::AI);
    CHECK(g.addresses().count("new-peer") == 0);  // enabled in the registry, no AI here
    CHECK(g.known_senders().count("new-peer") == 1 && g.known_senders().count("former") == 0);
    // Asking again does not start another wait.
    CHECK(g.sender("review", "200-0", "new-peer") == BusPeer::AI);
    g.refresh(local, 30005);
    CHECK(q.tickets.size() == 3);

    // A new delivery from a sender the roster does not name waits for its own lookup, then is filtered.
    CHECK(g.sender("review", "201-0", "local-only") == BusPeer::Pending);
    g.refresh(local, 30006);
    CHECK(q.tickets.size() == 4);
    CHECK(g.complete(4, roster(kUpdated), 30007));
    CHECK(g.sender("review", "201-0", "local-only") == BusPeer::Other);

    // An outdated reader returning grants alone cannot establish that a sender is unknown. The whole answer is
    // refused; the last roster is kept for history; nothing is decided; no address is given.
    CHECK(g.sender("review", "202-0", "new-peer") == BusPeer::Pending);
    g.refresh(local, 30008);
    CHECK(q.tickets.size() == 5);
    CHECK(g.complete(5, roster(kOwners), 30009));
    CHECK(g.problem().size() == 1 && g.problem()[0].kind == BusGrantsProblemKind::RosterUnreadable);
    CHECK(g.problem()[0].detail == "not_a_roster");
    CHECK(g.addresses().empty());
    CHECK(g.lookup_problems().count("review") == 1 &&
          g.lookup_problems().at("review").kind == BusGrantsProblemKind::RosterUnreadable);
    CHECK(g.known_senders().count("new-peer") == 1);
    CHECK(g.sender("review", "202-0", "new-peer") == BusPeer::Pending);
    // After a failure the next lookup waits its 5 s, even with a delivery waiting.
    g.refresh(local, 35008);
    CHECK(q.tickets.size() == 5);
    g.refresh(local, 35009);
    CHECK(q.tickets.size() == 6);
    CHECK(g.complete(6, roster(kUpdated), 35010));
    CHECK(g.problem().empty() && g.lookup_problems().empty());
    CHECK(g.sender("review", "202-0", "new-peer") == BusPeer::AI);

    // A roster with an address off this machine is refused whole; its new name is not learnt.
    CHECK(g.sender("review", "203-0", "extra") == BusPeer::Pending);
    g.refresh(local, 35011);
    CHECK(g.complete(7, roster(kUpdated + "extra\tclaude\t192.0.2.1:6379\n"), 35012));
    CHECK(!g.problem().empty() && g.addresses().count("review") == 0);
    CHECK(g.known_senders().count("extra") == 0);
    g.refresh(local, 40012);
    CHECK(g.complete(8, roster(kUpdated), 40013));
    CHECK(g.sender("review", "203-0", "extra") == BusPeer::Other);

    // A peer removed since the last roster must not pass on its old membership.
    CHECK(g.sender("review", "204-0", "new-peer") == BusPeer::Pending);
    g.refresh(local, 40014);
    CHECK(g.complete(9, roster(kInitial), 40015));
    CHECK(g.sender("review", "204-0", "new-peer") == BusPeer::Other);

    // With prefixed names the server passes the sprint's Redis: an AI its roster lists with no listener of its own,
    // walled, is given it. Not the admin (no sandbox), not an AI under another harness, not a roster name with no
    // AI here; and never an address off this machine's loopback, which the problem names.
    const std::string sprint = "127.0.0.1:6390";
    g.refresh(local, 80000, sprint);
    CHECK(g.complete(10, roster(kUpdated), 80000));
    g.refresh(local, 80001, sprint);
    CHECK(g.addresses().at("sprinter") == sprint);
    CHECK(g.addresses().at("review") == "127.0.0.1:6379");
    CHECK(g.addresses().count("admin") == 0);
    CHECK(g.addresses().count("author") == 0);
    CHECK(g.addresses().count("new-peer") == 0);
    CHECK(g.problem().empty());
    CHECK(g.sender("sprinter", "205-0", "review") == BusPeer::Pending);
    g.refresh(local, 80002, sprint);
    CHECK(g.complete(11, roster(kUpdated), 80003));
    CHECK(g.sender("sprinter", "205-0", "review") == BusPeer::AI);
    g.refresh(local, 80004, "192.0.2.1:6379");
    CHECK(g.addresses().count("sprinter") == 0);
    CHECK(g.problem().size() == 1 && g.problem()[0].kind == BusGrantsProblemKind::SprintBusNotLoopback &&
          g.problem()[0].detail == "192.0.2.1:6379");
    g.refresh(local, 80005);
    CHECK(g.addresses().count("sprinter") == 0 && g.problem().empty());

    // An AI no longer served loses its inbox and its waiting delivery.
    CHECK(g.sender("review", "206-0", "x") == BusPeer::Pending);
    local.erase("review");
    g.refresh(local, 80006);
    CHECK(g.addresses().count("review") == 0 && g.inspect("review").delivery_id.empty());
    CHECK(g.sender("review", "206-0", "x") == BusPeer::Pending);
    // No AI at all: everything goes, and the query still in flight ends unheard.
    g.refresh(local, 200000);
    const std::uint64_t flying = g.inspect("sprinter").in_flight;
    CHECK(flying != 0);
    g.refresh({}, 200001);
    CHECK(g.addresses().empty() && g.known_senders().empty() && g.lookup_problems().empty() && g.problem().empty());
    CHECK(g.complete(flying, roster(kUpdated), 200002));
    CHECK(!g.inspect("sprinter").has_roster && g.known_senders().empty());
    g.refresh({}, 300000);
    CHECK(g.inspect("sprinter").in_flight == 0);  // nobody to serve: no query
}

void each_failure_named() {
    struct Case {
        BusRosterQueryEnd end;
        const char* detail;
    };
    std::vector<Case> cases(5);
    cases[0].detail = "not_launched";
    cases[1].end.launched = true;
    cases[1].end.timed_out = true;
    cases[1].end.out = kUpdated;
    cases[1].detail = "timed_out";
    cases[2].end.launched = true;
    cases[2].end.signaled = true;
    cases[2].end.exit_code = 9;
    cases[2].end.out = kUpdated;
    cases[2].detail = "signal 9";
    cases[3].end.launched = true;
    cases[3].end.exit_code = 1;
    cases[3].end.out = kUpdated;
    cases[3].detail = "exit 1";
    cases[4].end = roster("");
    cases[4].detail = "not_a_roster";
    for (const Case& c : cases) {
        FakeQuery q;
        BusGrants g(q.submit());
        g.refresh({{"review", "codex"}}, 0);
        CHECK(g.complete(1, c.end, 0));
        CHECK(g.problem().size() == 1 && g.problem()[0].kind == BusGrantsProblemKind::RosterUnreadable &&
              g.problem()[0].detail == c.detail);
        CHECK(!g.inspect("review").has_roster && g.addresses().empty());
    }
}

void start_refused() {
    FakeQuery q;
    q.refuse = true;
    BusGrants g(q.submit());
    const std::map<std::string, std::string> local{{"review", "codex"}};
    g.refresh(local, 100);
    CHECK(g.inspect("review").in_flight == 0 && g.inspect("review").started == 0);
    CHECK(g.problem().size() == 1 && g.problem()[0].kind == BusGrantsProblemKind::ReaderNotStarted &&
          g.problem()[0].detail == "no worker");
    CHECK(g.lookup_problems().at("review").kind == BusGrantsProblemKind::ReaderNotStarted);
    q.refuse = false;
    g.refresh(local, 5099);
    CHECK(q.tickets.empty());
    g.refresh(local, 5100);
    CHECK(q.tickets.size() == 1 && q.tickets[0] == 1);
    CHECK(g.complete(1, roster(kUpdated), 5101));
    CHECK(g.problem().empty() && g.addresses().at("review") == "127.0.0.1:6379");
    // No submit function at all is a refused start, never a crash.
    BusGrants none(BusGrants::Submit{});
    none.refresh(local, 0);
    CHECK(none.problem().size() == 1 && none.problem()[0].kind == BusGrantsProblemKind::ReaderNotStarted);
}

}  // namespace

int main() {
    parse_refusals();
    endpoints();
    grants_as_v1();
    each_failure_named();
    start_refused();
    std::printf("app_bus_bus_grants_test: %d checks, %d failed\n", g_checks, g_failed);
    return g_failed == 0 ? 0 : 1;
}

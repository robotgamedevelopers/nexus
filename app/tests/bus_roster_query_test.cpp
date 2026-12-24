// The registry query behind BusGrants (app/engine/bus_roster_query.h): v1's policy part (policy/ai_identity.py
// bus_roster at v1.0.80) from nova-config's answer to the nexus-bus-roster-v1 text, the walled-runner request, and a
// run's end. Nothing runs: no programs, no time, no sockets.
//
// With no argument: every case that v2 meets. With "walled_reaches_registry": the one case v2 does not meet yet
// (the query run as a walled seat cannot reach the registry until the runner's pinned_helper_net_tcp, #2151, is
// used). It prints `BUS_ROSTER walled_reaches_registry V1-NOT-MET` only at that one check, after its rig held.
#include "app/engine/bus_roster_query.h"

#include <cstdio>
#include <cstring>
#include <string>

namespace {

using namespace nexus::app;
using namespace nexus::app::engine;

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

std::string answer(const std::string& items) {
    return R"({"result":{"status":"ok"},"items":[)" + items + "]}";
}

std::string row(const std::string& fields) { return R"({"kind":"friend","fields":{)" + fields + "}}"; }

bool refused(const std::string& json, const char* why_has) {
    std::string text = "untouched", why;
    const bool ok = bus_roster_from_friend_list(json, text, why);
    return !ok && text == "untouched" && why.find(why_has) != std::string::npos;
}

void from_friend_list() {
    const std::string json = answer(
        row(R"("name":"rowan","harness":"claude","enabled":true,"startup":{"bus_owner":"nexus-server","bus_listener":"127.0.0.1:6379","no_sandbox":true})") +
        "," + row(R"("name":"emma","harness":"codex","enabled":true,"startup":null)") + "," +
        row(R"("name":"off","harness":"codex","enabled":false,"startup":7)") + "," +
        R"({"kind":"machine","fields":{"name":"hulk"}})" + "," +
        row(R"("name":"ext","harness":"vendor.x:y/z-1","enabled":true,"startup":{"bus_owner":"elsewhere","bus_listener":"nonsense"}})") +
        "," + row(R"("name":"walled","harness":"grok","enabled":true,"startup":{"no_sandbox":false}})"));
    std::string text, why;
    CHECK(bus_roster_from_friend_list(json, text, why));
    CHECK(text == "nexus-bus-roster-v1\n"
                  "rowan\tclaude\t127.0.0.1:6379\tno-sandbox\n"
                  "emma\tcodex\t\tsandbox\n"
                  "ext\tvendor.x:y/z-1\t\tsandbox\n"
                  "walled\tgrok\t\tsandbox\n");
    // What the policy prints, BusGrants reads, as v1's server does.
    bus::BusRoster r;
    CHECK(bus::parse_bus_roster(text, r) && r.size() == 4 && r.at("rowan").no_sandbox &&
          r.at("rowan").address == "127.0.0.1:6379" && r.at("ext").harness == "vendor.x:y/z-1");
    CHECK(bus_roster_from_friend_list(answer(""), text, why) && text == "nexus-bus-roster-v1\n");

    // Each of v1's refusals refuses the whole answer.
    CHECK(refused("not json", "not JSON"));
    CHECK(refused(R"({"result":{"status":"error"},"items":[]})", "could not read"));
    CHECK(refused(R"({"result":{"status":"ok"}})", "could not read"));
    CHECK(refused(R"({"result":"ok","items":[]})", "could not read"));
    CHECK(refused(R"([])", "could not read"));
    CHECK(refused(answer("7"), "invalid AI registry item"));
    CHECK(refused(answer(R"({"fields":{}})"), "invalid AI registry item"));
    CHECK(refused(answer(R"({"kind":"friend"})"), "invalid AI registry fields"));
    CHECK(refused(answer(row(R"("name":"a","harness":"codex","enabled":1)")), "invalid AI registry fields"));
    CHECK(refused(answer(row(R"("name":"a/b","harness":"codex","enabled":true)")), "invalid AI name or harness"));
    CHECK(refused(answer(row(R"("name":"-a","harness":"codex","enabled":true)")), "invalid AI name or harness"));
    CHECK(refused(answer(row("\"name\":\"" + std::string(129, 'a') + R"(","harness":"codex","enabled":true)")),
                  "invalid AI name or harness"));
    CHECK(refused(answer(row(R"("name":"a","harness":"co dex","enabled":true)")), "invalid AI name or harness"));
    CHECK(refused(answer(row(R"("name":"a","enabled":true)")), "invalid AI name or harness"));
    CHECK(refused(answer(row(R"("name":"a","harness":"codex","enabled":true)") + "," +
                         row(R"("name":"a","harness":"claude","enabled":true)")),
                  "duplicate enabled rows"));
    // A disabled row of the same name is no duplicate.
    CHECK(bus_roster_from_friend_list(answer(row(R"("name":"a","harness":"codex","enabled":true)") + "," +
                                             row(R"("name":"a","harness":"claude","enabled":false)")),
                                      text, why));
    CHECK(refused(answer(row(R"("name":"a","harness":"codex","enabled":true,"startup":[])")), "must be an object"));
    CHECK(refused(answer(row(R"("name":"a","harness":"codex","enabled":true,"startup":{"bus_owner":"nexus-server"})")),
                  "requires startup.bus_listener"));
    CHECK(refused(answer(row(R"("name":"a","harness":"codex","enabled":true,"startup":{"bus_owner":"nexus-server","bus_listener":""})")),
                  "requires startup.bus_listener"));
    for (const char* bad : {"192.0.2.1:6379", "127.0.0.1:0", "127.0.0.1:06379", "127.0.0.1:65536", "127.0.0.1:"}) {
        CHECK(refused(answer(row(std::string(R"("name":"a","harness":"codex","enabled":true,"startup":{"bus_owner":"nexus-server","bus_listener":")") +
                                 bad + "\"}")),
                      "must be 127.0.0.1:<port>"));
    }
    CHECK(refused(answer(row(R"("name":"a","harness":"codex","enabled":true,"startup":{"no_sandbox":"yes"})")),
                  "invalid no_sandbox"));
}

void run_request() {
    WalledRunRequest req;
    AsyncConnectionTag conn{7, 3};
    CHECK(make_bus_roster_run_request("admin-ai", conn, false, req).ok());
    CHECK(req.mode == WalledRunMode::PinnedHelper);
    CHECK(req.helper_name == "nova-config");
    CHECK((req.argv == std::vector<std::string>{"friend", "list", "--json"}));
    CHECK(req.caller_ai == "admin-ai" && req.conn == conn);
    CHECK(req.timeout_ms == 6000);
    CHECK(req.output_cap_override && req.output_cap_override->head_bytes == kBusRosterCaptureBytes);
    CHECK(req.untrusted_env.empty());
}

void run_end() {
    WalledRunResult run;
    run.ok = run.launched = true;
    run.exit_code = 0;
    run.stdout_text = answer(row(R"("name":"emma","harness":"codex","enabled":true)"));
    bus::BusRosterQueryEnd end = bus_roster_query_end(run);
    CHECK(end.launched && !end.timed_out && !end.signaled && end.exit_code == 0);
    CHECK(end.out == "nexus-bus-roster-v1\nemma\tcodex\t\tsandbox\n");
    // Each end that is not a roster reaches BusGrants as one: no text.
    WalledRunResult bad = run;
    bad.stdout_text = "{";
    CHECK(bus_roster_query_end(bad).out.empty());
    bad = run;
    bad.exit_code = 1;
    end = bus_roster_query_end(bad);
    CHECK(end.out.empty() && end.exit_code == 1);
    bad = run;
    bad.stdout_truncated = true;
    CHECK(bus_roster_query_end(bad).out.empty());
    bad = run;
    bad.timed_out = true;
    end = bus_roster_query_end(bad);
    CHECK(end.out.empty() && end.timed_out);
    bad = run;
    bad.cancelled = true;
    CHECK(bus_roster_query_end(bad).signaled);
    bad = run;
    bad.launched = false;
    CHECK(!bus_roster_query_end(bad).launched && bus_roster_query_end(bad).out.empty());
    // Through BusGrants: the query's answer gives the AI its listener's address.
    bus::BusGrants grants([](std::uint64_t, std::string&) { return true; });
    grants.refresh({{"emma", "codex"}}, 0);
    run.stdout_text = answer(row(R"("name":"emma","harness":"codex","enabled":true,"startup":{"bus_owner":"nexus-server","bus_listener":"127.0.0.1:6380"})"));
    CHECK(grants.complete(1, bus_roster_query_end(run), 0));
    CHECK(grants.addresses().count("emma") == 1 && grants.addresses().at("emma") == "127.0.0.1:6380");
}

// v1's server reads the registry for every AI it serves. v2's query for a walled seat needs the registry's TCP port
// opened to a pinned helper, which the merged runner does not offer yet.
int walled_reaches_registry() {
    WalledRunRequest req;
    // The rig: the same request, unwalled, is made.
    if (!make_bus_roster_run_request("admin-ai", AsyncConnectionTag{1, 1}, false, req).ok() ||
        req.helper_name != "nova-config") {
        std::fprintf(stderr, "rig: the unwalled request was not made\n");
        return 1;
    }
    WalledRunRequest walled;
    if (!make_bus_roster_run_request("emma", AsyncConnectionTag{2, 1}, true, walled).ok()) {
        std::puts("BUS_ROSTER walled_reaches_registry V1-NOT-MET");
        return 1;
    }
    std::puts("BUS_ROSTER walled_reaches_registry met: take its expected-fail mark off");
    return 0;
}

}  // namespace

int main(int argc, char** argv) {
    if (argc > 1) {
        if (std::strcmp(argv[1], "walled_reaches_registry") == 0) return walled_reaches_registry();
        std::fprintf(stderr, "unknown case %s\n", argv[1]);
        return 2;
    }
    from_friend_list();
    run_request();
    run_end();
    std::printf("app_engine_bus_roster_query_test: %d checks, %d failed\n", g_checks, g_failed);
    return g_failed == 0 ? 0 : 1;
}

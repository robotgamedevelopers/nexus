#include "server/service_manifest.h"

#include <cstdio>
#include <string>
#include <utility>
#include <vector>

using nexus::server::ManagedService;
using nexus::server::parseServiceManifest;
using nexus::server::sprintBusAddress;

int main() {
    const std::string fields = R"("name":"worker","owner":"nexus-server","cwd":"/srv/test","log":"/tmp/test.log","env":{"HOME":"/srv/test","PATH":"/bin:/usr/bin"})";
    const std::string args = R"("argv":["worker","space and \"quote\"","$unchanged",""])";
    const auto manifest = [](const std::string& rows) { return "{\"version\":1,\"services\":[" + rows + "]}"; };
    const auto row = [&](const std::string& extra) { return "{" + fields + "," + args + extra + "}"; };
    const std::string external = R"({"name":"hostjob","owner":"host"},{"name":"unassigned"},{"name":"paused","owner":"nexus-server","enabled":false})";
    std::vector<ManagedService> services;
    std::string why;
    if (!parseServiceManifest(manifest(external + "," + row(",\"every\":2")), services, why) ||
        services.size() != 1 || services[0].everySeconds != 2 ||
        services[0].argv != std::vector<std::string>{"worker", "space and \"quote\"", "$unchanged", ""}) {
        std::fprintf(stderr, "valid service list: %s\n", why.c_str());
        return 1;
    }
    const auto accepted = services;
    for (const auto& invalid : std::vector<std::string>{
        manifest(row(",\"every\":1.5")), manifest(row(",\"every\":-1")), manifest(row(",\"every\":4294967296")),
        manifest(row(",\"env\":{}")), manifest(row(",\"owenr\":\"host\"")), manifest(row(",\"enabled\":0")),
        manifest(row(",\"every\":2") + "," + row(",\"every\":1")),
        manifest("{" + fields + R"(,"argv":["bad\u0000word"]})"),
        manifest("{" + fields + R"(,"argv":["relative/exec"]})"),
        "{\"version\":2,\"services\":[]}", "{\"version\":true,\"services\":[]}",
        std::string(1024 * 1024 + 1, ' ')}) {
        if (parseServiceManifest(invalid, services, why) || services != accepted || why.empty()) {
            std::fprintf(stderr, "invalid manifest replaced the live configuration\n");
            return 1;
        }
    }
    if (!parseServiceManifest(manifest(""), services, why) || !services.empty()) return 1;
    const auto sprint = row(",\"feature\":\"sprint\"");
    if (!parseServiceManifest(manifest(sprint), services, why) || services.size() != 1) return 1;
    if (!parseServiceManifest("{\"version\":1,\"sprint_enabled\":false,\"services\":[" + sprint + "]}", services, why)
        || !services.empty()) return 1;

    // The sprint's Redis: NOVA_BUS_REDIS of the service that runs `nova-sprint run` by an absolute path, also under a
    // nova-secrets wrapper, as tools/sprint finds it; nothing for a worker, a relative or other program, a disabled or
    // stopped sprint, or a run that names no Redis.
    const auto sprintRow = [](const std::string& name, const std::string& argv, const std::string& redis) {
        return R"({"name":")" + name + R"(","owner":"nexus-server","feature":"sprint","cwd":"/srv","log":"/srv/log","env":{"HOME":"/srv","PATH":"/bin")" +
               (redis.empty() ? std::string() : R"(,"NOVA_BUS_REDIS":")" + redis + "\"") + R"(},"argv":[)" + argv + "]}";
    };
    const std::string run = R"("/srv/.local/bin/nova-secrets","exec","--only","NOVA_PG_PASSWORD","--","/opt/nova/bin/nova-sprint","run")";
    const std::string worker = R"("/opt/nova/bin/nova-sprint","worker")";
    for (const auto& [rows, expected] : std::vector<std::pair<std::string, std::string>>{
             {sprintRow("worker", worker, "127.0.0.1:6380") + "," + sprintRow("sprint-run", run, "127.0.0.1:6379"), "127.0.0.1:6379"},
             {sprintRow("worker", worker, "127.0.0.1:6380"), ""},
             {sprintRow("relative", R"("nova-sprint","run")", "127.0.0.1:6379"), ""},
             {sprintRow("wrapped", R"("/usr/bin/env","bin/nova-sprint","run")", "127.0.0.1:6379"), ""},
             {sprintRow("other", R"("/opt/nova/bin/not-nova-sprint","run")", "127.0.0.1:6379"), ""},
             {sprintRow("unnamed", run, ""), ""},
             {R"({"name":"off","owner":"nexus-server","enabled":false})" + std::string(",") + sprintRow("worker", worker, "127.0.0.1:6380"), ""}}) {
        if (!parseServiceManifest(manifest(rows), services, why) || sprintBusAddress(services) != expected) {
            std::fprintf(stderr, "the sprint's Redis of %s is not \"%s\": %s\n", rows.c_str(), expected.c_str(), why.c_str());
            return 1;
        }
    }
    if (!parseServiceManifest("{\"version\":1,\"sprint_enabled\":false,\"services\":[" + sprintRow("sprint-run", run, "127.0.0.1:6379") + "]}",
                              services, why) || !sprintBusAddress(services).empty()) {
        std::fprintf(stderr, "a stopped sprint named its Redis\n");
        return 1;
    }
    return 0;
}

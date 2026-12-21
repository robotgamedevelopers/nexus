#include "app/broker/registry_tool.h"
#include "core/tests/check.h"

#include <string>

namespace {
using namespace nexus::app::broker;

void summary_cutoff() {
    std::string names;
    std::string shown;
    for (int i = 1; i <= 40; ++i) {
        const std::string host = "node" + std::to_string(i);
        names += (i == 1 ? "\"" : ",\"") + host + "\"";
        shown += (i == 1 ? "" : ", ") + host;
    }
    const std::string full = R"({"overflow":{"hosts":[)" + names + R"(,"node41"]},"exact":{"hosts":[)" +
                             names + "]}}";
    std::string why;
    const std::string summary = inventory_summary(full, why);
    CHECK(why.empty());
    CHECK(summary.find("inventory (summary): 41 hosts in 2 groups.") == 0);
    CHECK(summary.find("\nexact (40): " + shown + "\noverflow (41): " + shown + " ... +1 more\n") !=
          std::string::npos);
    CHECK(summary.find("node41") == std::string::npos);

    // The display limit leaves the last host selectable.
    JsonValue selected;
    const std::string tail = inventory_hosts(full, {"node41"}, why);
    CHECK(why.empty());
    CHECK(parse_json(tail, selected, why));
    CHECK(dump_json(selected) == R"({"_meta":{"hostvars":{}},"overflow":{"hosts":["node41"]}})");
}

void host_selection() {
    const std::string full = R"({
        "west":{"hosts":["c","b","a"]},
        "east":{"hosts":["b"]},
        "_meta":{"hostvars":{"b":{"id":2},"a":{"id":1},"extra":{"id":4}}}
    })";
    std::string why;
    JsonValue selected;
    const std::string subset = inventory_hosts(full, {"b", "c", "b"}, why);
    CHECK(why.empty());
    CHECK(parse_json(subset, selected, why));
    CHECK(dump_json(selected) ==
          R"({"_meta":{"hostvars":{"b":{"id":2}}},"east":{"hosts":["b"]},"west":{"hosts":["c","b"]}})");

    CHECK(inventory_hosts(full, {"a", "missing"}, why).empty());
    CHECK(why == R"(nexus_registry: inventory has no host "missing"; its hosts are a, b, c, extra)");
    CHECK(inventory_summary(R"({"_meta":null,"empty":null})", why).find("0 hosts in 1 groups.") != std::string::npos);
    CHECK(why.empty());
    CHECK(inventory_summary(R"({"west":{"hosts":false}})", why).empty());
    CHECK(why.find("group west:") != std::string::npos);
}
}  // namespace

int main() {
    summary_cutoff();
    host_selection();
    return check::finish("registry_inventory_test");
}

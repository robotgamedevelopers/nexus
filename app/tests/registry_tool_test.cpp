// nexus application, layer A7: nexus_registry and nexus_config at v1 parity (app/broker/registry_tool.h).
// Each check names the v1 behaviour it holds: tools/secrets/registry.go, registry_inventory.go, tools/config/call.go,
// tools/capabilities/grants.go and hints.go.
#include "app/broker/json.h"
#include "app/broker/mcp_server.h"
#include "app/broker/registry_tool.h"
#include "tests/check.h"

#include <cstdio>
#include <filesystem>
#include <memory>
#include <fstream>
#include <string>
#include <vector>
#if !defined(_WIN32)
#include <sys/stat.h>
#include <unistd.h>
#endif

namespace {

using namespace nexus::app::broker;

class RecordingRunner final : public ProcessRunner {
public:
    std::vector<CommandSpec> specs;
    std::vector<int> timeouts;
    CommandOutput next;
    CommandOutput run(const CommandSpec& spec, int timeout_seconds, std::string_view) override {
        specs.push_back(spec);
        timeouts.push_back(timeout_seconds);
        return next;
    }
};

bool has(const std::vector<std::string>& v, const std::string& s) {
    for (const auto& e : v) if (e == s) return true;
    return false;
}

bool contains(const std::string& text, const std::string& part) { return text.find(part) != std::string::npos; }

const GrantCheck kNone = [](const std::string&, const std::string&) { return false; };

void test_permit_reads_writes_and_server_flags() {
    // Every AI reads.
    for (const std::vector<std::string>& a : std::vector<std::vector<std::string>>{
             {"help"}, {"help", "machine", "set"}, {"schema"}, {"inventory"}, {"inventory", "--list"},
             {"inventory", "--host", "b1"}, {"inventory", "--group", "bench"}, {"inventory", "--hosts", "a,b"},
             {"history"}, {"history", "machine", "b1", "--since", "24h", "--max", "5", "--json"},
             {"history", "--max=3"}, {"machine", "list"}, {"rented", "list", "--json"}, {"friend", "show", "emma"},
             {"model", "show", "x", "--json"}}) {
        CHECK(registry_permit(a, false, "emma", kNone, "/g").empty());
    }
    // Reads outside the grammar are refused without the admin mark, and the refusal names the grammar.
    for (const std::vector<std::string>& a : std::vector<std::vector<std::string>>{
             {"schema", "x"}, {"inventory", "--list", "--host", "b1"}, {"machine"}, {"machine", "drop", "b1"},
             {"bogus", "list"}, {"history", "a", "b", "c"}, {"machine", "show", "--json"}}) {
        CHECK(contains(registry_permit(a, false, "emma", kNone, "/g"), "without the admin mark an AI runs help"));
    }
    // A write needs registry.<kind>.<op>; the refusal names it, who grants it and the exact line.
    const std::string r = registry_permit({"machine", "set", "b1", "--note", "x"}, false, "emma", kNone, "/srv/tool-grants");
    CHECK(contains(r, "nova-config: machine set requires the registry.machine.set capability, which emma does not hold"));
    CHECK(contains(r, "adding the line \"emma registry.machine.set\" to /srv/tool-grants"));
    std::string grant;
    const GrantCheck only_set = [](const std::string& ai, const std::string& cap) {
        return ai == "emma" && cap == "registry.machine.set";
    };
    CHECK(registry_permit({"machine", "set", "b1"}, false, "emma", only_set, "/g", &grant).empty());
    CHECK(grant == "registry.machine.set");
    CHECK(!registry_permit({"machine", "remove", "b1"}, false, "emma", only_set, "/g").empty());
    CHECK(!registry_permit({"machine", "set", "b1"}, false, "rowan", only_set, "/g").empty());
    // The admin runs nova-config with its arguments as given.
    CHECK(registry_permit({"machine", "remove", "b1"}, true, "rowan", kNone, "/g").empty());
    CHECK(registry_permit({"schema", "anything"}, true, "rowan", kNone, "/g").empty());
    // friend watch streams: refused for every AI, the admin too, with the call that answers now.
    CHECK(contains(registry_permit({"friend", "watch"}, true, "rowan", kNone, "/g"), "nexus_registry [\"friend\", \"list\"]"));
    CHECK(!registry_permit({"friend", "watch", "--output", "/x"}, false, "emma", kNone, "/g").empty());
    // --pg, --actor and --output are nexus's, one dash or two, with or without "=": refused for every AI.
    for (const char* f : {"--pg", "-pg", "--pg=postgres://x", "--actor", "-actor=glenn", "--output", "-output=/x"}) {
        CHECK(contains(registry_permit({"machine", "set", "b1", f}, true, "rowan", kNone, "/g"), "set by nexus"));
        CHECK(contains(registry_permit({"history", f}, false, "emma", kNone, "/g"), "set by nexus"));
    }
    CHECK(registry_permit({"machine", "set", "b1", "--pgx", "1"}, true, "rowan", kNone, "/g").empty());
}

void test_tool_grants_file() {
#if !defined(_WIN32)
    const std::filesystem::path dir = std::filesystem::temp_directory_path() / ("nexus-registry-grants-" + std::to_string(::getpid()));
    std::filesystem::remove_all(dir);
    std::filesystem::create_directories(dir);
    const std::string path = (dir / "tool-grants").string();
    auto write = [&](const std::string& text, int mode) {
        std::ofstream(path, std::ios::trunc) << text;
        ::chmod(path.c_str(), static_cast<mode_t>(mode));
    };
    write("# grants\nemma registry.machine.set\n\nrowan fleet.run\n", 0600);
    CHECK(tool_grants_allow(path, "emma", "registry.machine.set"));
    CHECK(!tool_grants_allow(path, "emma", "registry.machine.add"));
    CHECK(!tool_grants_allow(path, "rowan", "registry.machine.set"));
    CHECK(!tool_grants_allow(path, "bad name", "registry.machine.set"));
    write("emma registry.machine.set\n", 0644);       // group/other may read: not the server's word
    CHECK(!tool_grants_allow(path, "emma", "registry.machine.set"));
    write("emma registry.machine.set\nemma registry.machine.add extra\n", 0600);   // one malformed line: nothing
    CHECK(!tool_grants_allow(path, "emma", "registry.machine.set"));
    write("emma registry.machine.set\n", 0600);
    const std::string link = (dir / "link").string();
    CHECK(::symlink(path.c_str(), link.c_str()) == 0);
    CHECK(!tool_grants_allow(link, "emma", "registry.machine.set"));   // never through a link
    CHECK(!tool_grants_allow((dir / "absent").string(), "emma", "registry.machine.set"));
    CHECK(default_tool_grants_path({"HOME=/Users/x"}) == "/Users/x/.nexus/server/tool-grants");
    CHECK(default_tool_grants_path({"PATH=/bin"}).empty());
    std::filesystem::remove_all(dir);
#endif
}

void test_inventory_shapes_and_hints() {
    const std::string full =
        R"({"bench":{"hosts":["b1","b2"]},"all":{"hosts":["b1","b2","s1"]},"services":{"hosts":["s1"]},)"
        R"("_meta":{"hostvars":{"b1":{"ansible_host":"10.0.0.1"},"b2":{"ansible_host":"10.0.0.2"},"s1":{"ansible_host":"10.0.0.3"}}}})";
    std::string why;
    const std::string sum = inventory_summary(full, why);
    CHECK(why.empty());
    CHECK(contains(sum, "inventory (summary): 3 hosts in 3 groups."));
    CHECK(contains(sum, "\nall (3): b1, b2, s1\nbench (2): b1, b2\nservices (1): s1\n"));
    const std::string g = inventory_group(full, "services", why);
    CHECK(why.empty());
    CHECK(g == "{\n  \"_meta\": {\n    \"hostvars\": {\n      \"s1\": {\n        \"ansible_host\": \"10.0.0.3\"\n      }\n    }\n  },\n"
               "  \"services\": {\n    \"hosts\": [\n      \"s1\"\n    ]\n  }\n}\n");
    const std::string h = inventory_hosts(full, {"b2"}, why);
    CHECK(why.empty());
    CHECK(contains(h, "\"all\": {\n    \"hosts\": [\n      \"b2\"\n    ]\n  }") && contains(h, "\"bench\"") &&
          !contains(h, "\"services\"") && !contains(h, "10.0.0.1"));
    (void)inventory_group(full, "nope", why);
    CHECK(contains(why, "inventory has no group \"nope\"; its groups are all, bench, services"));
    why.clear();
    (void)inventory_hosts(full, {"zz"}, why);
    CHECK(contains(why, "inventory has no host \"zz\""));
    why.clear();
    (void)inventory_summary("garbage", why);
    CHECK(contains(why, "is not the JSON nexus expects (invalid character 'g' looking for beginning of value)"));

    CHECK(nova_config_hints("done\nnext: nova-config machine show b1 --actor glenn\n") ==
          "done\nnext: nexus_registry {\"args\":[\"machine\",\"show\",\"b1\"]}\n");
    CHECK(nova_config_hints("ok, run: nova-fleet rented") == "ok, run: nexus_fleet {\"action\":\"rented\"}");
    CHECK(nova_config_hints("next: nova-config a | b") == "next: nova-config a | b");
    CHECK(nova_config_hints("xnext: nova-config a") == "xnext: nova-config a");
}

struct Bridge {
    RecordingRunner runner;
    std::unique_ptr<McpServer> srv;
    explicit Bridge(std::vector<std::string> env) {
        BrokerConfig cfg;
        cfg.directory.nova_bin_dir = "/opt/nova/bin";
        cfg.directory.enable_host_nova_bridge = true;
        cfg.process_runner = &runner;
        cfg.inherited_env = std::move(env);
        srv = std::make_unique<McpServer>(std::move(cfg));
    }
    std::string call(const CallerContext& c, const std::string& tool, const std::string& args, bool& is_err) {
        static int id = 1;
        const std::string reply = srv->handle_json(c, "{\"jsonrpc\":\"2.0\",\"id\":" + std::to_string(id++) +
                                                          ",\"method\":\"tools/call\",\"params\":{\"name\":\"" + tool +
                                                          "\",\"arguments\":" + args + "}}");
        JsonValue doc;
        std::string why;
        is_err = true;
        if (!parse_json(reply, doc, why)) return reply;
        const JsonValue* res = doc.find("result");
        if (!res) return reply;
        res->get_bool("isError", is_err);
        const JsonValue* content = res->find("content");
        std::string txt;
        if (content && content->is_array() && !content->array_val.empty()) content->array_val[0].get_string("text", txt);
        return txt;
    }
};

void test_bridge_runs_nova_config_as_v1() {
    Bridge b({"PATH=/usr/bin:/bin", "HOME=/nonexistent-registry-test", "NOVA_PG_DSN=postgres://reg@db:5432/fleet",
              "NOVA_PG_PASSWORD=pw-test", "NOVA_ACTOR=spoofed"});
    CallerContext emma{"emma", "glenn", "mas-bandwidth", false, "sess-reg", false, {}, {}, ""};
    CallerContext admin = emma;
    admin.ai_name = "rowan";
    admin.is_admin = true;
    admin.session_id = "sess-reg-adm";
    bool err = false;
    b.runner.next.exit_code = 0;
    b.runner.next.stdout_text = "b1\n";

    // nova-config takes no --as: its arguments go as given, the actor through NOVA_ACTOR, the registry from NOVA_PG_*.
    (void)b.call(emma, "nexus_registry", R"({"args":["machine","list"]})", err);
    CHECK(!err);
    CHECK(b.runner.specs.size() == 1);
    CHECK((b.runner.specs.back().argv == std::vector<std::string>{"/opt/nova/bin/nova-config", "machine", "list"}));
    CHECK(has(b.runner.specs.back().env, "NOVA_ACTOR=emma"));
    CHECK(!has(b.runner.specs.back().env, "NOVA_ACTOR=spoofed"));
    CHECK(has(b.runner.specs.back().env, "NOVA_PG_DSN=postgres://reg@db:5432/fleet"));
    CHECK(has(b.runner.specs.back().env, "NOVA_PG_PASSWORD=pw-test"));
    CHECK(b.runner.timeouts.back() == 120);

    // A write without the capability never runs; the admin's does.
    const std::string refused = b.call(emma, "nexus_registry", R"({"args":["machine","set","b1","--note","x"]})", err);
    CHECK(err && contains(refused, "requires the registry.machine.set capability"));
    CHECK(b.runner.specs.size() == 1);
    (void)b.call(admin, "nexus_registry", R"({"args":["machine","set","b1","--note","x"],"timeoutSeconds":7200})", err);
    CHECK(!err && b.runner.specs.size() == 2 && b.runner.timeouts.back() == 7200);
    CHECK(has(b.runner.specs.back().env, "NOVA_ACTOR=rowan"));
    // A child of the admin is not the admin.
    CallerContext child = admin;
    child.is_child = true;
    child.session_id = "sess-reg-child";
    (void)b.call(child, "nexus_registry", R"({"args":["machine","remove","b1"]})", err);
    CHECK(err && b.runner.specs.size() == 2);

    // friend watch and the server's flags never run.
    CHECK(contains(b.call(admin, "nexus_registry", R"({"args":["friend","watch"]})", err), "friend watch streams") && err);
    CHECK(contains(b.call(admin, "nexus_registry", R"({"args":["machine","set","b1","--actor","glenn"]})", err), "set by nexus") && err);
    CHECK(b.runner.specs.size() == 2);
    (void)b.call(emma, "nexus_registry", R"({"action":"machine list"})", err);   // v1's schema: args, not action
    CHECK(err && b.runner.specs.size() == 2);
    (void)b.call(emma, "nexus_registry", R"({"args":[]})", err);
    CHECK(err && b.runner.specs.size() == 2);

    // inventory alone is a summary made from nova-config's whole inventory.
    b.runner.next.stdout_text = R"({"bench":{"hosts":["b1"]},"_meta":{"hostvars":{"b1":{}}}})";
    const std::string inv = b.call(emma, "nexus_registry", R"({"args":["inventory"]})", err);
    CHECK(!err && contains(inv, "inventory (summary): 1 hosts in 1 groups.") && contains(inv, "bench (1): b1"));
    CHECK((b.runner.specs.back().argv == std::vector<std::string>{"/opt/nova/bin/nova-config", "inventory", "--list"}));

    // nova-config's refusal and exit come back as its own.
    b.runner.next.exit_code = 1;
    b.runner.next.stdout_text.clear();
    b.runner.next.stderr_text = "nova-config: no machine b9\n";
    CHECK(contains(b.call(emma, "nexus_registry", R"({"args":["machine","show","b9"]})", err), "no machine b9") && err);
}

void test_bridge_nexus_config_structured_request() {
    Bridge b({"PATH=/usr/bin:/bin", "HOME=/nonexistent-registry-test"});
    CallerContext emma{"emma", "glenn", "mas-bandwidth", false, "sess-cfg", false, {}, {}, ""};
    CallerContext admin = emma;
    admin.ai_name = "rowan";
    admin.is_admin = true;
    admin.session_id = "sess-cfg-adm";
    bool err = false;
    b.runner.next.exit_code = 0;
    b.runner.next.stdout_text = "[]\n";

    (void)b.call(emma, "nexus_config", R"({"action":"machine list"})", err);
    CHECK(!err && (b.runner.specs.back().argv == std::vector<std::string>{"/opt/nova/bin/nova-config", "machine", "list", "--json"}));
    CHECK(b.runner.timeouts.back() == 15);
    (void)b.call(emma, "nexus_config", R"({"action":"history","kind":"machine","name":"b1","since":"24h","limit":5})", err);
    CHECK(!err && (b.runner.specs.back().argv == std::vector<std::string>{"/opt/nova/bin/nova-config", "history", "machine", "b1",
                                                                         "--json", "--since", "24h", "--max", "5"}));
    (void)b.call(emma, "nexus_config", R"({"action":"inventory","name":"b1"})", err);
    CHECK(!err && (b.runner.specs.back().argv == std::vector<std::string>{"/opt/nova/bin/nova-config", "inventory", "--host", "b1"}));
    const std::size_t ran = b.runner.specs.size();

    // A write: the admin's runs with nexus's --actor; emma's needs registry.<kind>.<op>.
    CHECK(contains(b.call(emma, "nexus_config", R"({"action":"machine set","name":"b1","fields":{"note":"x"}})", err),
                   "requires the registry.machine.set capability") && err);
    CHECK(b.runner.specs.size() == ran);
    (void)b.call(admin, "nexus_config", R"({"action":"machine set","name":"b1","fields":{"note":"x","cores":"8"},"reason":"why","dryRun":true})", err);
    CHECK(!err && (b.runner.specs.back().argv == std::vector<std::string>{"/opt/nova/bin/nova-config", "machine", "set", "b1",
                                                                         "--actor", "rowan", "--cores=8", "--note=x",
                                                                         "--reason", "why", "--dry-run"}));

    // friend watch (which v2 ran by default) and the rest never run.
    for (const char* bad : {R"({})", R"({"action":"friend watch"})", R"({"action":"fleet apply","name":"p","runId":"r1"})",
                            R"({"action":"machine list","fields":{"note":"x"}})", R"({"action":"machine remove","name":"b1","fields":{"note":"x"}})",
                            R"({"action":"machine list","args":["x"]})", R"({"action":"machine set","name":"--actor"})",
                            R"({"action":"history","name":"b1"})", R"({"action":"machine list","waitSeconds":2})"}) {
        (void)b.call(admin, "nexus_config", bad, err);
        CHECK(err);
    }
    CHECK(b.runner.specs.size() == ran + 1);

    // v1's own words (tools/config/call.go): the cursor first, configActions, a field the kind has not, runId.
    CHECK(b.call(emma, "nexus_config", R"({"action":"machine list","waitSeconds":2})", err) == "invalid watch cursor" && err);
    CHECK(b.call(emma, "nexus_config", R"({"action":"machine list","runId":"r1"})", err) == "runId only applies to fleet jobs" && err);
    CHECK(contains(b.call(admin, "nexus_config", R"({"action":"machine set","name":"b1","fields":{"colour":"red"}})", err),
                   "inventory (name: one host), friend watch, or fleet targets|rented|commit-guard|apply|status|cancel;") && err);
    CHECK(b.runner.specs.size() == ran + 1);
}

void test_server_dir_grants_and_error_newline() {
#if !defined(_WIN32)
    const std::filesystem::path dir = std::filesystem::temp_directory_path() / ("nexus-registry-server-" + std::to_string(::getpid()));
    std::filesystem::remove_all(dir);
    std::filesystem::create_directories(dir);
    const std::string grants = (dir / "tool-grants").string();
    std::ofstream(grants) << "emma registry.machine.set\n";
    ::chmod(grants.c_str(), 0600);
    RecordingRunner runner;
    BrokerConfig cfg;
    cfg.directory.nova_bin_dir = "/opt/nova/bin";
    cfg.directory.server_dir = dir.string();
    cfg.process_runner = &runner;
    cfg.inherited_env = {"PATH=/usr/bin:/bin", "HOME=/nonexistent-registry-test"};
    McpServer srv(std::move(cfg));
    CallerContext emma{"emma", "glenn", "mas-bandwidth", false, "sess-sd", false, {}, {}, ""};
    runner.next.exit_code = 0;
    const std::string reply = srv.handle_json(emma, R"({"jsonrpc":"2.0","id":1,"method":"tools/call","params":{"name":"nexus_registry","arguments":{"args":["machine","set","b1","--note","x"]}}})");
    CHECK(runner.specs.size() == 1);   // granted through <server_dir>/tool-grants
    const std::string refused = srv.handle_json(emma, R"({"jsonrpc":"2.0","id":2,"method":"tools/call","params":{"name":"nexus_registry","arguments":{"args":["machine","remove","b1"]}}})");
    CHECK(contains(refused, "to " + grants + ";"));
    // nova-config's failure comes back with its trailing newlines trimmed, as v1's error did.
    runner.next.exit_code = 1;
    runner.next.stderr_text = "nova-config: no machine b9\n\n";
    const std::string failed = srv.handle_json(emma, R"({"jsonrpc":"2.0","id":3,"method":"tools/call","params":{"name":"nexus_registry","arguments":{"args":["machine","show","b9"]}}})");
    CHECK(contains(failed, "\"nova-config: no machine b9\""));
    std::filesystem::remove_all(dir);
#endif
}

}  // namespace

int main() {
    test_permit_reads_writes_and_server_flags();
    test_tool_grants_file();
    test_inventory_shapes_and_hints();
    test_bridge_runs_nova_config_as_v1();
    test_bridge_nexus_config_structured_request();
    test_server_dir_grants_and_error_newline();
    return check::finish("app_registry_tool_test");
}

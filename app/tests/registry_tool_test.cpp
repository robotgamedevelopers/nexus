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
    std::vector<std::string> inputs;
    CommandOutput next;
    CommandOutput run(const CommandSpec& spec, int timeout_seconds, std::string_view stdin_data) override {
        specs.push_back(spec);
        timeouts.push_back(timeout_seconds);
        inputs.emplace_back(stdin_data);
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
    // v2 refuses --pg, --actor and --output for every caller, the admin included. One dash or two, with or without "=".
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
    explicit Bridge(std::vector<std::string> env, std::string server = {}, std::string config_sidecar = {}) {
        BrokerConfig cfg;
        cfg.directory.nova_bin_dir = "/opt/nova/bin";
        cfg.directory.server_dir = std::move(server);
        cfg.directory.config_sidecar = std::move(config_sidecar);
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

    // friend watch never runs, the admin included. --pg, --actor and --output are refused for every caller.
    CHECK(contains(b.call(admin, "nexus_registry", R"({"args":["friend","watch"]})", err), "friend watch streams") && err);
    CHECK(contains(b.call(admin, "nexus_registry", R"({"args":["machine","set","b1","--actor","glenn"]})", err), "set by nexus") && err);
    CHECK(b.runner.specs.size() == 2);
    CHECK(contains(b.call(emma, "nexus_registry", R"({"args":["machine","list","--pg","postgres://elsewhere/nova"]})", err), "set by nexus") && err);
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
    b.runner.next.stdout_text = "database: postgres://reg@db:5432/fleet\n";
    b.runner.next.stderr_text = "nova-config: no machine b9 (pw-test)\n";
    const std::string failure = b.call(emma, "nexus_registry", R"({"args":["machine","show","b9"]})", err);
    CHECK(err && failure == "database: <NOVA_PG_DSN>\nnova-config: no machine b9 (<NOVA_PG_CONFIG_PASSWORD>)");

    const auto audit = b.srv->default_audit().snapshot();
    CHECK(!audit.empty() && audit.back().reason == failure);

    const auto ran = b.runner.specs.size();
    CHECK(contains(b.call(emma, "nexus_registry", R"({"args":["help"],"timeoutSeconds":0})", err),
                   "at least 1") && err);
    CHECK(b.runner.specs.size() == ran);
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
    CHECK(contains(refused, grants));
    CHECK(!contains(refused, "the server's tool-grants"));
    // nova-config's failure comes back with its trailing newlines trimmed, as v1's error did.
    runner.next.exit_code = 1;
    runner.next.stderr_text = "nova-config: no machine b9\n\n";
    const std::string failed = srv.handle_json(emma, R"({"jsonrpc":"2.0","id":3,"method":"tools/call","params":{"name":"nexus_registry","arguments":{"args":["machine","show","b9"]}}})");
    CHECK(contains(failed, "\"nova-config: no machine b9\""));
    std::filesystem::remove_all(dir);
#endif
}

void test_config_validation_before_dispatch() {
    const CallerContext emma{"emma", "glenn", "mas-bandwidth", true, "sess-config", false, {}, {}, ""};
    Bridge legacy({});
    Bridge local({}, "/example/server", "/opt/nexus/bin/nexus-config");
    bool err = false;
    for (auto* bridge : {&legacy, &local}) {
        for (const char* invalid : {
            R"({"action":"machine frob"})",
            R"({"action":"history","kind":"spaceship"})",
            R"({"action":"history","name":"alder"})",
            R"({"action":"machine show","name":"-x"})",
            R"({"action":"machine list","reason":"why"})",
            R"({"action":"machine show","name":"alder","dryRun":true})",
            R"({"action":"machine remove","name":"alder","fields":{"address":"x"}})",
            R"({"action":"machine set","name":"alder","fields":{"colour":"red"}})",
            R"({"action":"friend set","name":"alder","fields":{"note":123}})",
        }) {
            CHECK(contains(bridge->call(emma, "nexus_config", invalid, err), "invalid config arguments:") && err);
        }
        CHECK(contains(bridge->call(emma, "nexus_config", R"({"action":"machine list","waitSeconds":2})", err),
                       "invalid watch cursor") && err);
        CHECK(contains(bridge->call(emma, "nexus_config", R"({"action":"machine list","runId":"r1"})", err),
                       "nexus_config: fleet jobs are not ported yet") && err);
        CHECK(contains(bridge->call(emma, "nexus_config", R"({"action":"fleet apply"})", err),
                       "nexus_config: fleet jobs are not ported yet") && err);
        CHECK(bridge->runner.specs.empty());
    }
    CHECK(contains(legacy.call(emma, "nexus_config", R"({"action":"machine remove","name":"alder"})", err),
                   "local config helper is not configured") && err);
    CHECK(contains(legacy.call(emma, "nexus_config", R"({"args":["-output=file"]})", err), "set by nexus") && err);
    CHECK(legacy.runner.specs.empty());
    legacy.runner.next.exit_code = 0;
    legacy.runner.next.stdout_text = "fixture watch";
    CHECK(legacy.call(emma, "nexus_config", "{}", err) == "fixture watch" && !err);
    CHECK(legacy.runner.specs.size() == 1);
    if (legacy.runner.specs.size() == 1) {
        CHECK((legacy.runner.specs.front().argv ==
               std::vector<std::string>{"/opt/nova/bin/nova-config", "friend", "watch", "--as", "emma"}));
    }

#if !defined(_WIN32)
    {
        // A server directory and no helper binary still answers a missing config.* grant and an empty catalog
        // (origin/main tools/config/call.go decides both before it needs the store rows).
        const auto dir = std::filesystem::temp_directory_path() / ("nexus-config-unconfigured-" + std::to_string(::getpid()));
        std::filesystem::remove_all(dir);
        std::filesystem::create_directories(dir);
        Bridge bound({}, dir.string());
        const std::string denied = bound.call(emma, "nexus_config", R"({"action":"machine remove","name":"alder"})", err);
        CHECK(contains(denied, "requires the config.machine.remove capability") && err);
        CHECK(contains(denied, (dir / "tool-grants").string()));
        CHECK(!contains(denied, "the server's tool-grants"));
        CHECK(!contains(denied, "local config helper is not configured"));
        CHECK(contains(bound.call(emma, "nexus_config", R"({"action":"inventory"})", err),
                       "hold no machines") && err);
        std::filesystem::create_directories(dir / "fleet-config");
        const auto state = dir / "fleet-config" / "state.json";
        // ofstream follows the umask (often 0644). The catalog read rejects that mode, so a loose
        // file never reaches the JSON. 0600 is what the server writes.
        {
            std::ofstream(state) << R"({"Rows":{"machine":{"alder":{"Name":"alder"}}}})";
            ::chmod(state.c_str(), 0600);
        }
        CHECK(contains(bound.call(emma, "nexus_config", R"({"action":"inventory"})", err),
                       "local config helper is not configured") && err);
        {
            std::ofstream(state) << R"({"Rows":{"machine":{}}})";
            ::chmod(state.c_str(), 0600);
        }
        CHECK(contains(bound.call(emma, "nexus_config", R"({"action":"inventory"})", err),
                       "hold no machines") && err);
        CHECK(bound.runner.specs.empty());
        std::filesystem::remove_all(dir);
    }
#endif
}

void test_structured_local_config() {
#if !defined(_WIN32)
    const auto dir = std::filesystem::temp_directory_path() / ("nexus-local-config-" + std::to_string(::getpid()));
    std::filesystem::create_directories(dir);
    const auto grants = dir / "tool-grants";
    std::ofstream(grants) << "emma registry.friend.set\n";
    ::chmod(grants.c_str(), 0600);
    Bridge b({"PATH=/usr/bin:/bin", "NOVA_PG_PASSWORD=fixture-unused"}, dir.string(), "/opt/nexus/bin/nexus-config");
    const CallerContext emma{"emma", "glenn", "mas-bandwidth", true, "sess-config", false, {}, {}, ""};
    bool err = false;
    const std::string write = R"({"action":"friend set","name":"alder","fields":{"note":"New note"},"dryRun":true})";
    CHECK(contains(b.call(emma, "nexus_config", write, err), "requires the config.friend.set capability") && err);
    CHECK(b.runner.specs.empty());  // Registry grants and admin status do not authorize local config writes.
    CHECK(contains(b.call(emma, "nexus_config", R"({"action":"friend watch","waitSeconds":9})", err), "invalid watch cursor") && err);
    CHECK(b.runner.specs.empty());
    b.runner.next.exit_code = 0;
    b.runner.next.stdout_text = "fixture local record\n";
    CHECK(b.call(emma, "nexus_config", R"({"action":"friend show","name":"alder"})", err) == "fixture local record\n" && !err);
    CHECK(b.runner.specs.size() == 1);
    if (b.runner.specs.size() == 1) {
        const auto& spec = b.runner.specs.back();
        CHECK((spec.argv == std::vector<std::string>{"/opt/nexus/bin/nexus-config", "mcp-call", (dir / "fleet-config").string(), "emma"}));
        CHECK(!has(spec.env, "NOVA_PG_PASSWORD=fixture-unused"));
        CHECK(b.runner.timeouts.back() == 15);
        CHECK(contains(b.runner.inputs.back(), R"("name":"alder")"));
    }
    std::ofstream(grants, std::ios::app) << "emma config.friend.set\n";
    CHECK(b.call(emma, "nexus_config", write, err) == "fixture local record\n" && !err);
    CHECK(b.runner.specs.size() == 2);
    if (b.runner.specs.size() == 2) CHECK(contains(b.runner.inputs.back(), R"("dryRun":true)"));
    std::filesystem::remove_all(dir);
#endif
}

}  // namespace

int main() {
    test_permit_reads_writes_and_server_flags();
    test_tool_grants_file();
    test_inventory_shapes_and_hints();
    test_bridge_runs_nova_config_as_v1();
    test_server_dir_grants_and_error_newline();
    test_config_validation_before_dispatch();
    test_structured_local_config();
    return check::finish("app_registry_tool_test");
}

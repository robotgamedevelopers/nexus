// nexus application, layer A7: nexus_fleet takes `secrets` (v1 076cbed36, tools/nova/args.go fleetCommand, main.go
// fleetAllowed, record.go withSecrets and maskRun; tools/nova/main_test.go TestAPlayIsHandedTheSecretsItNames,
// TestSecretsNeedTheExecGrantAndPlainNames, TestMaskRunHidesTheValuesItWasNamed). A play that reads a secret from its
// environment (security-check's push key) is handed it by name, and its output comes back with each value as <NAME>.
//
// "unit" runs every check on a recording runner (no process). "functional" runs a stand-in nova-fleet, a shell script
// in this test's own directory, through HostProcessRunner, to show the value reaches the program and not the answer.
#include "app/broker/json.h"
#include "app/broker/mcp_server.h"
#include "app/broker/policy.h"
#include "app/broker/ssh_github.h"
#include "tests/check.h"

#include <cstring>
#include <filesystem>
#include <fstream>
#include <memory>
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
    CommandOutput next;
    CommandOutput run(const CommandSpec& spec, int, std::string_view) override {
        specs.push_back(spec);
        return next;
    }
};

// The default policy, with each query's `writes` kept: a call naming secrets is never a read.
class WritesPolicy final : public PolicyEvaluator {
public:
    explicit WritesPolicy(BrokerDirectory dir) : inner_(std::move(dir)) {}
    PolicyDecision evaluate(const PolicyQuery& query) const override {
        if (query.tool == "nexus_fleet") writes.push_back(query.writes);
        return inner_.evaluate(query);
    }
    mutable std::vector<bool> writes;

private:
    DefaultPolicyEvaluator inner_;
};

bool has(const std::vector<std::string>& v, const std::string& s) {
    for (const auto& e : v) if (e == s) return true;
    return false;
}

std::size_t count_prefix(const std::vector<std::string>& v, const std::string& prefix) {
    std::size_t n = 0;
    for (const auto& e : v) if (e.rfind(prefix, 0) == 0) ++n;
    return n;
}

bool contains(const std::string& text, const std::string& part) { return text.find(part) != std::string::npos; }

BrokerDirectory fixture_directory(const std::string& bin_dir) {
    BrokerDirectory d;
    d.nova_bin_dir = bin_dir;
    d.enable_host_nova_bridge = true;
    d.raw_secrets_for_tests["PUSH_KEY"] = "fixture-push-value-123";
    d.raw_secrets_for_tests["PUSH_KEY_LONG"] = "fixture-push-value-123-and-more";
    d.raw_secrets_for_tests["OTHER"] = "fixture-other-value";
    return d;
}

struct Bridge {
    RecordingRunner runner;
    std::unique_ptr<WritesPolicy> policy;
    DefaultSecretRedactor redactor;
    std::unique_ptr<McpServer> srv;
    int id = 1;
    explicit Bridge(BrokerDirectory dir = fixture_directory("/opt/nova/bin"), ProcessRunner* real = nullptr) {
        runner.next.exit_code = 0;
        policy = std::make_unique<WritesPolicy>(dir);
        BrokerConfig cfg;
        cfg.directory = std::move(dir);
        cfg.policy_override = policy.get();
        cfg.redactor_override = &redactor;
        cfg.process_runner = real != nullptr ? real : &runner;
        cfg.inherited_env = {"PATH=/usr/bin:/bin", "HOME=/nonexistent-fleet-secrets-test"};
        srv = std::make_unique<McpServer>(std::move(cfg));
    }
    std::string call(const CallerContext& c, const std::string& tool, const std::string& args, bool& is_err) {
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

CallerContext admin_ai() { return CallerContext{"rowan", "owner-a", "robotgamedevelopers", true, "sess-adm", false, {}, {}, ""}; }
CallerContext plain_ai() { return CallerContext{"emma", "owner-a", "robotgamedevelopers", false, "sess-emma", false, {}, {}, ""}; }

// TestAPlayIsHandedTheSecretsItNames: each name once, its value in the play's environment, the play's own command line
// unchanged, and its output back with the value as <NAME>; stderr too.
void test_a_play_is_handed_the_secrets_it_names() {
    Bridge b;
    b.runner.next.stdout_text = "push with fixture-push-value-123 ok\n";
    b.runner.next.stderr_text = "warning: fixture-push-value-123 seen\n";
    bool err = true;
    const std::string out = b.call(admin_ai(), "nexus_fleet",
                                   R"({"action":"security-check","args":["--","-l","uptime"],"secrets":["PUSH_KEY","PUSH_KEY"]})",
                                   err);
    CHECK(!err);
    CHECK(out == "push with <PUSH_KEY> ok\nwarning: <PUSH_KEY> seen\n");
    CHECK(!contains(out, "fixture-push-value-123"));
    CHECK(b.runner.specs.size() == 1);
    if (b.runner.specs.size() == 1) {
        const CommandSpec& spec = b.runner.specs.back();
        CHECK((spec.argv == std::vector<std::string>{"/opt/nova/bin/nova-fleet", "security-check", "--as", "rowan", "--",
                                                     "-l", "uptime"}));
        CHECK(has(spec.env, "PUSH_KEY=fixture-push-value-123"));
        CHECK(count_prefix(spec.env, "PUSH_KEY=") == 1);
        // Only the names asked for.
        CHECK(count_prefix(spec.env, "OTHER=") == 0);
        CHECK(count_prefix(spec.env, "PUSH_KEY_LONG=") == 0);
    }
    // Registered with the broker's redactor, as nexus_secrets exec registers what it hands.
    CHECK(b.redactor.redact("x fixture-push-value-123 y") == "x <REDACTED> y");
    // A read verb (health) is a change once it names secrets; with none it is still a read.
    CHECK(b.policy->writes.size() == 1 && b.policy->writes.back());
    (void)b.call(admin_ai(), "nexus_fleet", R"({"action":"health","secrets":["PUSH_KEY"]})", err);
    CHECK(!err && b.policy->writes.size() == 2 && b.policy->writes.back());
    const std::string unnamed = b.call(admin_ai(), "nexus_fleet", R"({"action":"health"})", err);
    CHECK(!err && b.policy->writes.size() == 3 && !b.policy->writes.back());
    // Not named this time, so not masked by name; the redactor that holds it since still keeps it out of the answer.
    CHECK(!contains(unnamed, "fixture-push-value-123") && contains(unnamed, "<REDACTED>"));
    if (b.runner.specs.size() == 3) CHECK(count_prefix(b.runner.specs.back().env, "PUSH_KEY=") == 0);
    // An empty list hands nothing and changes nothing.
    (void)b.call(admin_ai(), "nexus_fleet", R"({"action":"health","secrets":[]})", err);
    CHECK(!err && b.policy->writes.size() == 4 && !b.policy->writes.back());
}

// TestSecretsNeedTheExecGrantAndPlainNames, the grant half: in v2 only a non-child admin may hand secrets to a program
// (nexus_secrets exec's v2-secrets-exec-scope); v1's secrets.exec grant for other AIs is row 5.7's to decide. Nothing runs.
void test_secrets_are_scoped_as_exec() {
    Bridge b;
    bool err = false;
    std::string out = b.call(plain_ai(), "nexus_fleet", R"({"action":"health","secrets":["PUSH_KEY"]})", err);
    CHECK(err && contains(out, "v2-secrets-exec-scope"));
    CallerContext child = admin_ai();
    child.is_child = true;
    child.session_id = "sess-adm-child";
    out = b.call(child, "nexus_fleet", R"({"action":"plays","secrets":["PUSH_KEY"]})", err);
    CHECK(err && contains(out, "v2-secrets-exec-scope"));
    CHECK(b.runner.specs.empty());
    // The same AI without secrets is answered as before.
    (void)b.call(plain_ai(), "nexus_fleet", R"({"action":"plays"})", err);
    CHECK(!err && b.runner.specs.size() == 1);
}

// TestSecretsNeedTheExecGrantAndPlainNames, the names half, and v1's bound of 64 names (args.go fleetCommand).
void test_secret_names_are_plain_and_bounded() {
    Bridge b;
    bool err = false;
    for (const char* bad : {R"(["K=1"])", R"(["1K"])", R"([""])", R"(["K-1"])", R"([7])", R"("PUSH_KEY")"}) {
        const std::string out =
            b.call(admin_ai(), "nexus_fleet", std::string(R"({"action":"plays","secrets":)") + bad + "}", err);
        CHECK(err);
        CHECK(contains(out, "secrets: "));
    }
    std::string out = b.call(admin_ai(), "nexus_fleet", R"({"action":"plays","secrets":["K=1"]})", err);
    CHECK(err && contains(out, "letters, digits and _"));
    // 65 names, even one name 65 times, is over v1's bound; 64 is not.
    std::string many = "[";
    for (int i = 0; i < 65; ++i) many += std::string(i ? "," : "") + "\"PUSH_KEY\"";
    many += "]";
    out = b.call(admin_ai(), "nexus_fleet", R"({"action":"plays","secrets":)" + many + "}", err);
    CHECK(err && contains(out, "secrets: at most 64 names"));
    CHECK(b.runner.specs.empty());
    many = "[";
    for (int i = 0; i < 64; ++i) many += std::string(i ? "," : "") + "\"PUSH_KEY\"";
    many += "]";
    (void)b.call(admin_ai(), "nexus_fleet", R"({"action":"plays","secrets":)" + many + "}", err);
    CHECK(!err && b.runner.specs.size() == 1);
    if (b.runner.specs.size() == 1) CHECK(count_prefix(b.runner.specs.back().env, "PUSH_KEY=") == 1);
}

// secrets is nexus_fleet's field alone (v1's other helper tools decode with DisallowUnknownFields).
void test_secrets_only_on_nexus_fleet() {
    Bridge b;
    bool err = false;
    for (const char* tool : {"nexus_sandbox", "nexus_reserve", "nexus_roadmap", "nexus_go_cache_clean"}) {
        const std::string out = b.call(admin_ai(), tool, R"({"action":"check","secrets":["PUSH_KEY"]})", err);
        CHECK(err && contains(out, "unknown argument key 'secrets'"));
    }
    CHECK(b.runner.specs.empty());
}

// A name with no value is refused by name before anything runs, and no other value is handed.
void test_a_missing_secret_is_named_and_nothing_runs() {
    Bridge b;
    bool err = false;
    const std::string out =
        b.call(admin_ai(), "nexus_fleet", R"({"action":"security-check","secrets":["PUSH_KEY","NOT_STORED"]})", err);
    CHECK(err && contains(out, "secrets: not in the store: NOT_STORED"));
    CHECK(!contains(out, "fixture-push-value-123"));
    CHECK(b.runner.specs.empty());
}

// TestMaskRunHidesTheValuesItWasNamed: each value as <NAME>, the longest first (one value can hold another), every
// time it occurs; an empty value masks nothing.
void test_mask_longest_first() {
    const std::vector<std::pair<std::string, std::string>> values = {{"K", "s3cret"}, {"LONG", "s3cret-and-more"},
                                                                     {"EMPTY", ""}};
    CHECK(mask_handed_secrets("push s3cret ok\nlong s3cret-and-more plain\ntail s3cret", values) ==
          "push <K> ok\nlong <LONG> plain\ntail <K>");
    CHECK(mask_handed_secrets("s3crets3cret", values) == "<K><K>");
    CHECK(mask_handed_secrets("nothing here", values) == "nothing here");
    CHECK(mask_handed_secrets("", values).empty());
    // A value that reads like its own mark is still masked once, not forever.
    CHECK(mask_handed_secrets("<V>", {{"V", "<V>"}}) == "<V>");

    // Through the tool: a play printing both values gets each back as its own name.
    Bridge b;
    b.runner.next.stdout_text = "a fixture-push-value-123-and-more b fixture-push-value-123\n";
    bool err = true;
    const std::string out =
        b.call(admin_ai(), "nexus_fleet", R"({"action":"security-check","secrets":["PUSH_KEY","PUSH_KEY_LONG"]})", err);
    CHECK(!err && out == "a <PUSH_KEY_LONG> b <PUSH_KEY>\n");
    // And a spawn error that quoted a value.
    b.runner.next = CommandOutput{};
    b.runner.next.spawn_error = "could not start with fixture-push-value-123";
    const std::string spawn = b.call(admin_ai(), "nexus_fleet", R"({"action":"security-check","secrets":["PUSH_KEY"]})", err);
    CHECK(err && contains(spawn, "<PUSH_KEY>") && !contains(spawn, "fixture-push-value-123"));
}

// v1's schema (drivers/rpc/nexus_rpc/tools.json nexus_fleet): a `secrets` list of strings, with v1's description.
void test_schema_names_secrets() {
    bool found = false;
    for (const ToolSpec& t : build_broker_tool_registry(true)) {
        if (t.name != "nexus_fleet") continue;
        found = true;
        const JsonValue* props = t.input_schema.find("properties");
        const JsonValue* sec = props != nullptr ? props->find("secrets") : nullptr;
        CHECK(sec != nullptr);
        if (sec == nullptr) continue;
        std::string type, desc, item_type;
        sec->get_string("type", type);
        sec->get_string("description", desc);
        if (const JsonValue* items = sec->find("items")) items->get_string("type", item_type);
        CHECK(type == "array" && item_type == "string");
        CHECK(desc == "secret names put in its environment, as nexus_secrets exec only");
    }
    CHECK(found);
}

#if !defined(_WIN32)
// Functional: a stand-in nova-fleet (a shell script in this test's own directory) run by HostProcessRunner prints the
// value it was handed; the answer carries <PUSH_KEY>, never the value.
void test_functional_stand_in_play_reads_its_secret(const std::string& work) {
    namespace fs = std::filesystem;
    const fs::path bin = fs::path(work) / "bin";
    fs::create_directories(bin);
    const fs::path script = bin / "nova-fleet";
    {
        std::ofstream f(script);
        f << "#!/bin/sh\nprintf 'play %s got [%s]\\n' \"$1\" \"$PUSH_KEY\"\n";
    }
    ::chmod(script.c_str(), 0700);
    HostProcessRunner real;
    Bridge b(fixture_directory(bin.string()), &real);
    bool err = true;
    const std::string out = b.call(admin_ai(), "nexus_fleet", R"({"action":"security-check","secrets":["PUSH_KEY"]})", err);
    CHECK(!err);
    CHECK(out == "play security-check got [<PUSH_KEY>]\n");
    CHECK(!contains(out, "fixture-push-value-123"));
}
#endif

}  // namespace

int main(int argc, char** argv) {
    const bool functional = argc > 1 && std::strcmp(argv[1], "functional") == 0;
    if (!functional) {
        test_a_play_is_handed_the_secrets_it_names();
        test_secrets_are_scoped_as_exec();
        test_secret_names_are_plain_and_bounded();
        test_secrets_only_on_nexus_fleet();
        test_a_missing_secret_is_named_and_nothing_runs();
        test_mask_longest_first();
        test_schema_names_secrets();
        return check::finish("app_broker_fleet_secrets_test");
    }
#if !defined(_WIN32)
    // The working directory ctest gives this test (WORKING_DIRECTORY): this test's own.
    const std::string work = (std::filesystem::current_path() / "fleet-secrets-functional").string();
    std::error_code ec;
    std::filesystem::remove_all(work, ec);
    test_functional_stand_in_play_reads_its_secret(work);
    std::filesystem::remove_all(work, ec);
#else
    CHECK(true);
#endif
    return check::finish("app_broker_fleet_secrets_functional_test");
}

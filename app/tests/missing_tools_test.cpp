// nexus_ask_secret and project_shell. No clock, socket, or network: the runner and the prompt are fakes.
#include "app/broker/json.h"
#include "app/broker/mcp_server.h"
#include "tests/check.h"

#include <string>

namespace {

using namespace nexus::app::broker;

struct FakeRunner : ProcessRunner {
    int calls = 0;
    CommandSpec last;
    CommandOutput next;
    CommandOutput run(const CommandSpec& spec, int, std::string_view) override {
        ++calls;
        last = spec;
        return next;
    }
};

struct FakePrompt : VaultPromptHost {
    VaultPromptRequest seen;
    VaultPromptAnswer next;
    int calls = 0;
    VaultPromptAnswer prompt_secret(const VaultPromptRequest& req) override {
        ++calls;
        seen = req;
        return next;
    }
};

struct FakeStore : VaultSecretStore {
    std::string vault, key, value;
    bool write_secret(std::string_view vault_path, std::string_view key_name, std::string_view plaintext,
                      std::string& out_error) override {
        (void)out_error;
        vault = std::string(vault_path);
        key = std::string(key_name);
        value = std::string(plaintext);
        return true;
    }
};

CallerContext caller() {
    CallerContext c;
    c.ai_name = "emma";
    c.owner = "olive";
    c.account = "glenn";
    c.workspace_org = "example-org";
    c.session_id = "sess-1";
    return c;
}

BrokerConfig config(FakeRunner* runner, FakePrompt* prompt, FakeStore* store) {
    BrokerConfig cfg;
    cfg.directory.owner = "olive";
    cfg.directory.ai_work_root_base = "/private/var/tmp/nexus-git-501-johnny/v2-tools-missing";
    cfg.project_root = "/private/var/tmp/nexus-git-501-johnny/v2-tools-missing";
    cfg.project_home = "/Users/johnny-fixture-home";
    cfg.clock_ms = []() { return static_cast<std::uint64_t>(1700000000000ULL); };
    cfg.process_runner = runner;
    cfg.vault_prompt_host = prompt;
    cfg.vault_store = store;
    return cfg;
}

struct Reply {
    bool is_error = false;
    bool has_result = false;
    std::string text;
    std::string raw;
};

Reply call(McpServer& srv, const std::string& tool, const std::string& args_json, bool account_in_params = false) {
    std::string params = std::string("{\"name\":\"") + tool + "\",\"arguments\":" + args_json;
    if (account_in_params) params += ",\"account\":\"spoofed\"";
    params += "}";
    static int next_id = 1;
    const int id = next_id++;
    const std::string req = std::string("{\"jsonrpc\":\"2.0\",\"id\":") + std::to_string(id) +
                            ",\"method\":\"tools/call\",\"params\":" + params + "}";
    Reply r;
    r.raw = srv.handle_json(caller(), req);
    JsonValue doc;
    std::string why;
    if (!parse_json(r.raw, doc, why)) return r;
    const JsonValue* result = doc.find("result");
    if (result == nullptr) return r;
    r.has_result = true;
    result->get_bool("isError", r.is_error);
    const JsonValue* content = result->find("content");
    if (content && content->is_array() && !content->array_val.empty()) content->array_val[0].get_string("text", r.text);
    return r;
}

void test_ask_secret_and_spoof() {
    FakeRunner runner;
    FakePrompt prompt;
    FakeStore store;
    McpServer bare(config(&runner, nullptr, nullptr));
    Reply none = call(bare, "nexus_ask_secret", "{\"account\":\"acme\",\"what\":\"oauth-token\",\"why\":\"the login\"}");
    CHECK(none.has_result);
    CHECK(!none.is_error);
    CHECK(none.text == "refused: no-client");
    CHECK(prompt.calls == 0);

    Reply bad = call(bare, "nexus_ask_secret", "{\"account\":\".nope\",\"what\":\"oauth-token\",\"why\":\"the login\"}");
    CHECK(bad.text.find("refused: malformed (account must be") == 0);

    Reply spoof_tool = call(bare, "nexus_own", "{\"action\":\"list\",\"account\":\"acme\"}");
    CHECK(spoof_tool.is_error);
    CHECK(spoof_tool.text.find("SEC REFUSED") != std::string::npos);

    Reply spoof_params = call(bare, "nexus_ask_secret",
                              "{\"account\":\"acme\",\"what\":\"oauth-token\",\"why\":\"the login\"}", true);
    CHECK(!spoof_params.has_result);
    CHECK(spoof_params.raw.find("caller identity parameters are forbidden in JSON-RPC params") != std::string::npos);

    prompt.next.outcome = VaultPromptOutcome::Stored;
    prompt.next.secret_value = "super-secret-value";
    McpServer srv(config(&runner, &prompt, &store));
    Reply stored = call(srv, "nexus_ask_secret", "{\"account\":\"acme\",\"what\":\"oauth-token\",\"why\":\"the login\"}");
    CHECK(stored.has_result);
    CHECK(!stored.is_error);
    CHECK(stored.text == "stored");
    CHECK(stored.raw.find("super-secret-value") == std::string::npos);
    CHECK(prompt.calls == 1);
    CHECK(prompt.seen.ai == "emma");
    CHECK(prompt.seen.account == "acme");
    CHECK(prompt.seen.key_name == "oauth-token");
    CHECK(store.value == "super-secret-value");
    CHECK(store.key == "oauth-token");
}

void test_project_shell_runner() {
    FakeRunner runner;
    runner.next.exit_code = 0;
    runner.next.stdout_text = "hi\n";
    McpServer srv(config(&runner, nullptr, nullptr));
    Reply refused = call(srv, "project_shell", "{\"command\":\"ls /\"}");
    CHECK(refused.is_error);
    CHECK(refused.text.find("nexus forbids") != std::string::npos);
    CHECK(runner.calls == 0);

    Reply ok = call(srv, "project_shell", "{\"command\":\"echo hi\"}");
    CHECK(!ok.is_error);
    CHECK(ok.text.find("Exit 0") == 0);
    CHECK(ok.text.find("hi") != std::string::npos);
    CHECK(runner.calls == 1);
    CHECK(runner.last.argv.size() == 3);
    if (runner.last.argv.size() == 3) CHECK(runner.last.argv[2] == "echo hi");

    runner.next = CommandOutput{};
    runner.next.spawn_error = "no process runner installed in broker";
    Reply spawn = call(srv, "project_shell", "{\"command\":\"echo hi\"}");
    CHECK(spawn.is_error);
    CHECK(spawn.text == "no process runner installed in broker");
    CHECK(spawn.text.find("Exit 0") == std::string::npos);
}

}  // namespace

int main() {
    test_ask_secret_and_spoof();
    test_project_shell_runner();
    return check::failures() == 0 ? 0 : 1;
}

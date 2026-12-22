// nexus_ask_secret and project_shell stay refused. nexus_asked, nexus_rough_edge and nexus_source are the part-one tools.
// No clock, socket, or network. Files stay under the working directory. The runner and the prompt are fakes.
#include "app/broker/json.h"
#include "app/broker/mcp_server.h"
#include "tests/check.h"

#include <cstdint>
#include <filesystem>
#include <fstream>
#include <string>
#include <vector>
#if !defined(_WIN32)
#include <sys/stat.h>
#endif

namespace {

using namespace nexus::app::broker;
namespace fs = std::filesystem;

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

fs::path work_root() {
    const fs::path work = fs::current_path() / "missing-tools-work";
    fs::create_directories(work / "home");
    return work;
}

BrokerConfig config(FakeRunner* runner, FakePrompt* prompt, FakeStore* store) {
    const fs::path work = work_root();
    BrokerConfig cfg;
    cfg.directory.owner = "olive";
    cfg.directory.ai_work_root_base = work.string();
    cfg.project_root = work.string();
    cfg.project_home = (work / "home").string();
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

Reply call(McpServer& srv, const std::string& tool, const std::string& args_json, bool account_in_params = false,
           const CallerContext* who = nullptr) {
    std::string params = std::string("{\"name\":\"") + tool + "\",\"arguments\":" + args_json;
    if (account_in_params) params += ",\"account\":\"spoofed\"";
    params += "}";
    static int next_id = 1;
    const int id = next_id++;
    const std::string req = std::string("{\"jsonrpc\":\"2.0\",\"id\":") + std::to_string(id) +
                            ",\"method\":\"tools/call\",\"params\":" + params + "}";
    Reply r;
    r.raw = srv.handle_json(who != nullptr ? *who : caller(), req);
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

std::vector<std::string> listed(McpServer& srv, const CallerContext& who) {
    std::vector<std::string> names;
    const std::string raw = srv.handle_json(who, "{\"jsonrpc\":\"2.0\",\"id\":1,\"method\":\"tools/list\"}");
    JsonValue doc;
    std::string why;
    if (!parse_json(raw, doc, why) || doc.find("result") == nullptr) return names;
    const JsonValue* tools = doc.find("result")->find("tools");
    if (tools == nullptr || !tools->is_array()) return names;
    for (const JsonValue& t : tools->array_val) {
        std::string name;
        if (t.get_string("name", name)) names.push_back(name);
    }
    return names;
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
    CHECK(stored.text == "refused: no-client");
    CHECK(stored.raw.find("super-secret-value") == std::string::npos);
    CHECK(prompt.calls == 0);
    CHECK(store.value.empty());
    CHECK(store.key.empty());

    auto why_bytes = [](const unsigned char* bytes, std::size_t n) {
        std::string args = "{\"account\":\"acme\",\"what\":\"oauth-token\",\"why\":\"bad";
        args.append(reinterpret_cast<const char*>(bytes), n);
        args += "\"}";
        return args;
    };
    const unsigned char surrogate[] = {0xED, 0xA0, 0x80};
    Reply surr = call(srv, "nexus_ask_secret", why_bytes(surrogate, 3));
    CHECK(surr.has_result);
    CHECK(surr.text.find("malformed") != std::string::npos);
    CHECK(surr.text.find("why") != std::string::npos);
    const unsigned char too_big[] = {0xF4, 0x90, 0x80, 0x80};
    Reply big = call(srv, "nexus_ask_secret", why_bytes(too_big, 4));
    CHECK(big.has_result);
    CHECK(big.text.find("malformed") != std::string::npos);
    CHECK(big.text.find("why") != std::string::npos);
    CHECK(prompt.calls == 0);
    CHECK(store.value.empty());
}

void test_project_shell_runner() {
    FakeRunner runner;
    runner.next.exit_code = 0;
    runner.next.stdout_text = "hi\n";
    McpServer srv(config(&runner, nullptr, nullptr));
    Reply refused = call(srv, "project_shell", "{\"command\":\"ls /\"}");
    CHECK(refused.is_error);
    CHECK(refused.text == "refused: project_shell is not available on this server.");
    CHECK(runner.calls == 0);

    Reply ok = call(srv, "project_shell", "{\"command\":\"echo hi\"}");
    CHECK(ok.is_error);
    CHECK(ok.text == "refused: project_shell is not available on this server.");
    CHECK(runner.calls == 0);
}

void test_child_and_empty_house() {
    FakeRunner runner;
    BrokerConfig cfg = config(&runner, nullptr, nullptr);
    cfg.source_dir = work_root().string();
    McpServer adult(cfg);
    const auto adult_names = listed(adult, caller());
    bool adult_source = false;
    for (const auto& n : adult_names) adult_source = adult_source || n == "nexus_source";
    CHECK(adult_source);

    CallerContext child = caller();
    child.is_child = true;
    McpServer srv(cfg);
    const auto names = listed(srv, child);
    for (const char* hidden : {"nexus_asked", "nexus_rough_edge", "nexus_source", "nexus_ask_secret", "project_shell"}) {
        bool seen = false;
        for (const auto& n : names) seen = seen || n == hidden;
        CHECK(!seen);
    }
    Reply denied = call(srv, "nexus_asked", "{\"action\":\"show\"}", false, &child);
    CHECK(denied.is_error);
    CHECK(denied.text == "SEC REFUSED: child subagents cannot use nexus_asked");

    BrokerConfig empty = config(&runner, nullptr, nullptr);
    empty.house_dir.clear();
    McpServer no_house(empty);
    Reply mine = call(no_house, "nexus_rough_edge", "{\"action\":\"mine\"}");
    CHECK(mine.has_result);
    CHECK(mine.text.find("no house") != std::string::npos);
}

void write_file(const fs::path& path, const std::string& bytes) {
    fs::create_directories(path.parent_path());
    std::ofstream out(path, std::ios::binary | std::ios::trunc);
    out << bytes;
}

void test_source_grep() {
    FakeRunner runner;
    const fs::path root = work_root() / "source";
    std::error_code ec;
    fs::remove_all(root, ec);
    write_file(root / "src" / "a.txt", "xy\nletter d\n9\n");
    write_file(root / "src" / "redos.txt", std::string(40, 'a') + "!\n");
    BrokerConfig cfg = config(&runner, nullptr, nullptr);
    cfg.source_dir = root.string();
    McpServer srv(cfg);
    auto grep = [&](const std::string& pattern, const std::string& path) {
        JsonValue args = JsonValue::make_object();
        args.set("action", JsonValue::make_string("grep"));
        args.set("pattern", JsonValue::make_string(pattern));
        args.set("path", JsonValue::make_string(path));
        return call(srv, "nexus_source", dump_json(args));
    };
    Reply redos = grep("(a+)+$", "src/redos.txt");
    CHECK(redos.has_result);
    CHECK(!redos.is_error);
    CHECK(redos.text.find("No matches.") != std::string::npos);
    CHECK(redos.text.find("2000 ms") == std::string::npos);
    for (const char* pattern : {"()*", "($)*", "(^)*", "(|)*"}) {
        Reply r = grep(pattern, "src/a.txt");
        CHECK(r.has_result);
        CHECK(r.text.find("2000 ms") == std::string::npos);
        CHECK(r.text.find("timed out") == std::string::npos);
    }
    Reply digits = grep("\\d", "src/a.txt");
    CHECK(digits.has_result);
    CHECK(!digits.is_error);
    CHECK(digits.text.find("9") != std::string::npos);
    CHECK(digits.text.find("letter") == std::string::npos);
    for (const char* pattern : {"x()y", "x(|)y", "(?:xy)"}) {
        Reply r = grep(pattern, "src/a.txt");
        CHECK(r.has_result);
        CHECK(!r.is_error);
        CHECK(r.text.find("xy") != std::string::npos);
    }
    Reply braces = grep("a{2}", "src/a.txt");
    CHECK(braces.is_error);
    CHECK(braces.text.find("brace repeats {m,n} are not supported") != std::string::npos);

#if !defined(_WIN32)
    const fs::path pipe = root / "pipe";
    fs::remove(pipe, ec);
    CHECK(::mkfifo(pipe.c_str(), 0600) == 0);
    JsonValue read_args = JsonValue::make_object();
    read_args.set("action", JsonValue::make_string("read"));
    read_args.set("path", JsonValue::make_string("pipe"));
    Reply rd = call(srv, "nexus_source", dump_json(read_args));
    CHECK(rd.has_result);
    CHECK(rd.is_error);
    CHECK(rd.text.find("fifo") != std::string::npos);
    CHECK(rd.text.find("2000 ms") == std::string::npos);
    Reply gp = grep("x", "pipe");
    CHECK(gp.has_result);
    CHECK(gp.is_error);
    CHECK(gp.text.find("fifo") != std::string::npos);
    CHECK(gp.text.find("2000 ms") == std::string::npos);
#endif
}

}  // namespace

int main() {
    test_ask_secret_and_spoof();
    test_project_shell_runner();
    test_child_and_empty_house();
    test_source_grep();
    return check::failures() == 0 ? 0 : 1;
}

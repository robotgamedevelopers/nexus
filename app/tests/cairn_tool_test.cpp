// nexus application, layer A7: nexus_cairn at parity with v1 (main). The unit half checks the server's half of a call
// (store selection, the request, the guards, the answer) with a recording runner; the parity half runs v1's own
// nexus-cairn helper, when the build names one (NEXUS_TEST_CAIRN_HELPER), through every action and the home's own
// cairns, and checks v1's words.
#include "app/broker/cairn_tool.h"
#include "app/broker/json.h"
#include "app/broker/ssh_github.h"
#include "tests/check.h"

#include <filesystem>
#include <fstream>
#include <sstream>
#include <string>
#include <vector>
#if !defined(_WIN32)
#include <unistd.h>
#endif

namespace {

using namespace nexus::app::broker;
namespace fs = std::filesystem;

class RecordingRunner final : public ProcessRunner {
public:
    std::vector<CommandSpec> specs;
    std::vector<std::string> stdins;
    std::vector<int> timeouts;
    CommandOutput next;
    CommandOutput run(const CommandSpec& spec, int timeout_seconds, std::string_view stdin_data) override {
        specs.push_back(spec);
        stdins.emplace_back(stdin_data);
        timeouts.push_back(timeout_seconds);
        return next;
    }
};

class AllowAll final : public PolicyEvaluator {
public:
    mutable std::vector<PolicyQuery> seen;
    PolicyDecision evaluate(const PolicyQuery& q) const override {
        seen.push_back(q);
        PolicyDecision d;
        d.allowed = true;
        d.capability = "cairn." + q.action;
        return d;
    }
};

class DenyAll final : public PolicyEvaluator {
public:
    PolicyDecision evaluate(const PolicyQuery&) const override {
        PolicyDecision d;
        d.reason = "POLICY REFUSED by Starlark rule";
        d.capability = "cairn";
        return d;
    }
};

JsonValue parse(const std::string& s) {
    JsonValue v;
    std::string why;
    CHECK(parse_json(s, v, why));
    return v;
}

CallerContext caller(const std::string& ai, const std::string& session, bool child = false) {
    CallerContext c;
    c.ai_name = ai;
    c.owner = "glenn";
    c.workspace_org = "robotgamedevelopers";
    c.session_id = session;
    c.is_child = child;
    return c;
}

CairnToolConfig config(const std::string& helper, const std::string& root, const std::string& rowan_own) {
    CairnToolConfig cfg;
    cfg.helper = helper;
    cfg.store_root = root;
    cfg.own_cairns = [rowan_own](const std::string& ai) { return ai == "rowan" ? rowan_own : std::string(); };
    return cfg;
}

void test_ids() {
    CHECK(cairn_valid_id("7"));
    CHECK(cairn_valid_id("nexus-7"));
    CHECK(cairn_valid_id("a.b"));
    CHECK(cairn_valid_id("caf\xc3\xa9"));
    CHECK(!cairn_valid_id(""));
    CHECK(!cairn_valid_id(".."));
    CHECK(!cairn_valid_id("..."));
    CHECK(!cairn_valid_id("../x"));
    CHECK(!cairn_valid_id("a/b"));
    CHECK(!cairn_valid_id("a\\b"));
    CHECK(!cairn_valid_id("a."));
    CHECK(!cairn_valid_id("a b"));
    CHECK(!cairn_valid_id("a\nb"));
    CHECK(!cairn_valid_id("a\xc2\xa0z"));   // no-break space
    CHECK(!cairn_valid_id("a\xc2\x85z"));   // C1 control
    CHECK(!cairn_valid_id("\xff"));
    CHECK(!cairn_valid_id("CON"));
    CHECK(!cairn_valid_id("lpt1.txt"));
    CHECK(cairn_valid_id("com10"));
    CHECK(!cairn_valid_id(std::string(129, 'a')));
    CHECK(cairn_session_name("42") == "nexus-42");
}

// The stores come from the caller's bound session and the roster, never from an argument.
void test_store_selection() {
    RecordingRunner run;
    AllowAll allow;
    run.next.exit_code = 0;
    run.next.stdout_text = "Saved e1";
    const CairnToolConfig cfg = config("/opt/nexus/bin/nexus-cairn", "/state/cairn/", "/home/rowan/cairns");

    // No own cairns: nexus's per-session store, alone, as v1 without ais.json "cairns".
    const JsonValue args = parse(R"({"action":"append","entry":"e1","text":"first"})");
    BrokerInfraResult r = handle_cairn(caller("emma", "7"), args, allow, cfg, run, {"HOME=/h", "SECRET=x", "TMPDIR=/t"});
    CHECK(r.ok && r.text == "Saved e1");
    CHECK(run.specs.size() == 1);
    CHECK((run.specs[0].argv == std::vector<std::string>{"/opt/nexus/bin/nexus-cairn", "mcp-call", "/state/cairn/7"}));
    CHECK(run.specs[0].program == "/opt/nexus/bin/nexus-cairn");
    CHECK(run.stdins[0] == dump_json(args));
    CHECK(run.timeouts[0] == 15);
    bool leaked = false, tmp = false;
    for (const auto& kv : run.specs[0].env) {
        if (kv.rfind("SECRET=", 0) == 0) leaked = true;
        if (kv == "TMPDIR=/t") tmp = true;
    }
    CHECK(!leaked && tmp);
    CHECK(allow.seen.size() == 1 && allow.seen[0].tool == "nexus_cairn" && allow.seen[0].action == "append" &&
          allow.seen[0].writes);

    // Own cairns: the AI's store, session nexus-<id>, and nexus's store as the previous one (v1 drivers.cpp).
    r = handle_cairn(caller("rowan", "7"), parse(R"({"action":"index"})"), allow, cfg, run, {});
    CHECK(r.ok);
    CHECK((run.specs[1].argv == std::vector<std::string>{"/opt/nexus/bin/nexus-cairn", "mcp-call", "/home/rowan/cairns",
                                                          "nexus-7", "/state/cairn/7"}));
    CHECK(!allow.seen[1].writes);

    // A store named in the arguments is only the helper's to refuse (it takes v1's fields alone): it never moves one.
    r = handle_cairn(caller("emma", "7"), parse(R"({"action":"index","store":"/etc"})"), allow, cfg, run, {});
    CHECK(run.specs[2].argv.back() == "/state/cairn/7");
}

void test_guards() {
    RecordingRunner run;
    AllowAll allow;
    const CairnToolConfig cfg = config("/bin/nexus-cairn", "/state/cairn", "");

    // A child sub-agent reads and never writes.
    for (const char* a : {"append", "open", "import"}) {
        const BrokerInfraResult r =
            handle_cairn(caller("emma", "7", true), parse(std::string(R"({"action":")") + a + R"(","entry":"e","text":"t"})"),
                         allow, cfg, run, {});
        CHECK(!r.ok && r.refused && r.text.find("child") != std::string::npos);
    }
    CHECK(run.specs.empty());
    CHECK(handle_cairn(caller("emma", "7", true), parse(R"({"action":"receipt","entry":"e"})"), allow, cfg, run, {}).ok ==
          false);   // the runner answers exit -1 by default: it ran, the guard let a read through
    CHECK(run.specs.size() == 1);

    // A session ID that is not a safe path part never reaches the file system.
    const BrokerInfraResult bad = handle_cairn(caller("emma", "../x"), parse(R"({"action":"index"})"), allow, cfg, run, {});
    CHECK(!bad.ok && bad.refused);
    CHECK(run.specs.size() == 1);

    // No helper: said, not run.
    CairnToolConfig none = cfg;
    none.helper.clear();
    const BrokerInfraResult nh = handle_cairn(caller("emma", "7"), parse(R"({"action":"index"})"), allow, none, run, {});
    CHECK(!nh.ok && nh.text.find("not available") != std::string::npos);

    // Not an object; past 1 MiB.
    CHECK(!handle_cairn(caller("emma", "7"), parse("[1]"), allow, cfg, run, {}).ok);
    JsonValue big = JsonValue::make_object();
    big.set("action", JsonValue::make_string("append"));
    big.set("entry", JsonValue::make_string("e"));
    big.set("text", JsonValue::make_string(std::string(kCairnMaxRequestBytes, 'x')));
    const BrokerInfraResult b = handle_cairn(caller("emma", "7"), big, allow, cfg, run, {});
    CHECK(!b.ok && b.text == "Tool request exceeds 1 MiB");
    CHECK(run.specs.size() == 1);

    // The policy's refusal stands.
    DenyAll deny;
    const BrokerInfraResult d = handle_cairn(caller("emma", "7"), parse(R"({"action":"index"})"), deny, cfg, run, {});
    CHECK(!d.ok && d.refused && d.text == "POLICY REFUSED by Starlark rule");
    CHECK(run.specs.size() == 1);
}

// The answer: stdout on success; stderr, trimmed, on failure; a timeout with its limit (v1 tool-helper.ts).
void test_answers() {
    RecordingRunner run;
    AllowAll allow;
    const CairnToolConfig cfg = config("/bin/nexus-cairn", "/state/cairn", "");
    const JsonValue idx = parse(R"({"action":"index"})");

    run.next = CommandOutput{};
    run.next.exit_code = 1;
    run.next.stderr_text = "limit must be between 1 and 100\n";
    BrokerInfraResult r = handle_cairn(caller("emma", "7"), idx, allow, cfg, run, {});
    CHECK(!r.ok && !r.refused && r.text == "limit must be between 1 and 100");

    run.next = CommandOutput{};
    run.next.exit_code = 2;
    r = handle_cairn(caller("emma", "7"), idx, allow, cfg, run, {});
    CHECK(!r.ok && r.text == "Tool helper failed");

    run.next = CommandOutput{};
    run.next.timed_out = true;
    r = handle_cairn(caller("emma", "7"), idx, allow, cfg, run, {});
    CHECK(!r.ok && r.text == "Timed out after 15 s (the limit), killed: nexus-cairn did not answer in time.");

    run.next = CommandOutput{};
    run.next.spawn_error = "no such file";
    r = handle_cairn(caller("emma", "7"), idx, allow, cfg, run, {});
    CHECK(!r.ok && r.text.find("could not start") != std::string::npos);
}

// The tool's description and schema are v1's (tools.json), so an AI sees the same tool on v2.
void test_schema_is_v1s() {
    JsonValue schema;
    std::string why;
    CHECK(parse_json(kCairnInputSchema, schema, why));
#if defined(NEXUS_TEST_TOOLS_JSON)
    std::ifstream in(NEXUS_TEST_TOOLS_JSON);
    std::stringstream ss;
    ss << in.rdbuf();
    JsonValue tools;
    CHECK(parse_json(ss.str(), tools, why, false, 8u * 1024u * 1024u));
    const JsonValue* v1 = tools.find("nexus_cairn");
    CHECK(v1 != nullptr);
    if (v1 != nullptr) {
        std::string desc;
        CHECK(v1->get_string("description", desc) && desc == kCairnToolDescription);
        const JsonValue* s = v1->find("inputSchema");
        CHECK(s != nullptr && dump_json(*s) == dump_json(schema));
        const JsonValue* t = v1->find("timeoutSeconds");
        std::int64_t secs = 0;
        CHECK(t != nullptr && t->get_int("*", secs) && secs == kCairnTimeoutSeconds);
    }
#endif
    const JsonValue* props = schema.find("properties");
    const JsonValue* action = props != nullptr ? props->find("action") : nullptr;
    const JsonValue* actions = action != nullptr ? action->find("enum") : nullptr;
    CHECK(actions != nullptr && actions->array_val.size() == 12);
}

#if defined(NEXUS_TEST_CAIRN_HELPER) && !defined(_WIN32)
struct Parity {
    HostProcessRunner runner;
    AllowAll allow;
    CairnToolConfig cfg;
    BrokerInfraResult call(const std::string& ai, const std::string& json) {
        return handle_cairn(caller(ai, "7"), parse(json), allow, cfg, runner, {"PATH=/usr/bin:/bin", "TMPDIR=/tmp"});
    }
};

// v1's own helper, through the v2 broker: every action, nexus's store, then the home's cairns.
void test_parity_with_v1_helper() {
    const fs::path base = fs::temp_directory_path() / ("nexus-cairn-parity-" + std::to_string(::getpid()));
    fs::remove_all(base);
    fs::create_directories(base / "state" / "cairn");
    fs::create_directories(base / "home" / "cairns");
    Parity p;
    p.cfg = config(NEXUS_TEST_CAIRN_HELPER, (base / "state" / "cairn").string(), "");

    // nexus's per-session store (emma names no cairns).
    BrokerInfraResult r = p.call("emma", R"({"action":"index"})");
    CHECK(r.ok && r.text == "No notes yet.");
    r = p.call("emma", R"({"action":"open"})");
    CHECK(r.ok && r.text == "Session notes open");
    r = p.call("emma", R"({"action":"append","entry":"kex","text":"Post quantum mlkem key exchange protects the ssh links of the fleet."})");
    CHECK(r.ok && r.text == "Saved kex");
    r = p.call("emma", R"({"action":"append","entry":"kex","text":"Post quantum mlkem key exchange protects the ssh links of the fleet."})");
    CHECK(r.ok && r.text == "Already saved kex");
    r = p.call("emma", R"({"action":"append","entry":"kex","text":"other words"})");
    CHECK(!r.ok && r.text == "note ID already has a different record");
    r = p.call("emma", R"({"action":"append","entry":"bread","text":"Baking sourdough bread needs patience and a warm oven full of steam."})");
    CHECK(r.ok && r.text == "Saved bread");
    r = p.call("emma", R"({"action":"receipt","entry":"kex"})");
    CHECK(r.ok && r.text == "Post quantum mlkem key exchange protects the ssh links of the fleet.");
    r = p.call("emma", R"({"action":"index"})");
    CHECK(r.ok && r.text == "kex\nbread\n");
    r = p.call("emma", R"({"action":"index","limit":1})");
    CHECK(r.ok && r.text == "bread\n");
    r = p.call("emma", R"({"action":"search","query":"mlkem ssh"})");
    CHECK(r.ok && r.text.rfind("kex\t", 0) == 0);
    r = p.call("emma", R"({"action":"search","query":"zebra"})");
    CHECK(r.ok && r.text == "No matching notes.");
    r = p.call("emma", R"({"action":"import"})");
    CHECK(r.ok && r.text.find("Nothing to import") == 0);
    r = p.call("emma", R"({"action":"stats"})");
    CHECK(r.ok && r.text.find("STATS OK") != std::string::npos);
    r = p.call("emma", R"({"action":"check","text":"warm oven sourdough"})");
    CHECK(r.ok && r.text.find("MEMORY OK") != std::string::npos);
    r = p.call("emma", R"({"action":"document-search","query":"quantum","files":{"a.md":"Post quantum key exchange for links and more words.","b.md":"Bread and ovens and steam today."}})");
    CHECK(r.ok && r.text.find("SEARCH OK") != std::string::npos && r.text.find("a.md") != std::string::npos);
    r = p.call("emma", R"({"action":"verify","files":{"README.md":"See [guide](guide.md).","guide.md":"hello"}})");
    CHECK(r.ok && r.text.find("VERIFY OK") != std::string::npos);
    r = p.call("emma", R"({"action":"verify","files":{"README.md":"See [gone](missing.md)."}})");
    CHECK(!r.ok && r.text.find("VERIFY") != std::string::npos);
    r = p.call("emma", R"({"action":"self-talk","text":"I am always broken and unreliable."})");
    CHECK(r.text.find("STANDING") != std::string::npos || r.text.find("SELF-TALK") != std::string::npos);
    r = p.call("emma", R"({"action":"version"})");
    CHECK(r.ok && !r.text.empty());
    // v1's words for v1's refusals.
    r = p.call("emma", R"({"action":"index","limit":0})");
    CHECK(!r.ok && r.text == "limit must be between 1 and 100");
    r = p.call("emma", R"({"action":"index","bogus":1})");
    CHECK(!r.ok && r.text.find("nexus_cairn takes action, entry, text, query") != std::string::npos);
    r = p.call("emma", R"({"action":"append","entry":"../x","text":"t"})");
    CHECK(!r.ok && r.text == "provide a valid note ID");
    r = p.call("emma", R"({"action":"fly"})");
    CHECK(!r.ok && r.text.find("unknown note action") == 0);
    CHECK(fs::exists(base / "state" / "cairn" / "7" / "entries"));

    // The home keeps its own cairns: notes go there as nexus-7; nexus's store is read beside it and imported.
    const std::string own = (base / "home" / "cairns").string();
    p.cfg = config(NEXUS_TEST_CAIRN_HELPER, (base / "state" / "cairn").string(), own);
    // rowan reads emma's per-session store only because both are session 7 in this test; set it up for rowan.
    r = p.call("rowan", R"({"action":"receipt","entry":"kex"})");
    CHECK(r.ok && r.text == "Post quantum mlkem key exchange protects the ssh links of the fleet.");
    r = p.call("rowan", R"({"action":"index"})");
    CHECK(r.ok && r.text == "kex\nbread\n");
    r = p.call("rowan", R"({"action":"append","entry":"home","text":"Notes now live in the cairns of my own home directory."})");
    CHECK(r.ok && r.text == "Saved home");
    r = p.call("rowan", R"({"action":"import"})");
    CHECK(r.ok && r.text == "Copied 2 notes into " + own + " (session nexus-7); 0 already there");
    r = p.call("rowan", R"({"action":"import"})");
    CHECK(r.ok && r.text == "Copied 0 notes into " + own + " (session nexus-7); 2 already there");
    r = p.call("rowan", R"({"action":"search","query":"cairns home directory"})");
    CHECK(r.ok && r.text.rfind("home\t", 0) == 0);
    CHECK(fs::exists(base / "home" / "cairns" / "sessions"));
    std::error_code ec;
    CHECK(fs::exists(base / "home" / "cairns" / "entries" / "nexus-7", ec) ||
          fs::exists(base / "home" / "cairns" / "entries", ec));
    fs::remove_all(base);
}
#endif

}  // namespace

int main() {
    test_ids();
    test_store_selection();
    test_guards();
    test_answers();
    test_schema_is_v1s();
#if defined(NEXUS_TEST_CAIRN_HELPER) && !defined(_WIN32)
    test_parity_with_v1_helper();
#endif
    return check::finish("app_cairn_tool_test");
}

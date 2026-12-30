// nexus application, layer A7: nexus_fleet takes `secrets` (v1 076cbed36, tools/nova/args.go fleetCommand, main.go
// fleetAllowed, record.go withSecrets and maskRun; tools/nova/main_test.go TestAPlayIsHandedTheSecretsItNames,
// TestSecretsNeedTheExecGrantAndPlainNames, TestMaskRunHidesTheValuesItWasNamed). A play that reads a secret from its
// environment (security-check's push key) is handed it by name, and its output comes back with each value as <NAME>.
//
// "unit" runs every check on a recording runner (no process). "functional" runs a stand-in nova-fleet, a shell script
// in this test's own directory, through HostProcessRunner, to show the value reaches the program and not the answer.
//
// The values are made up, each of letters no other value and nothing else the tests write uses, so tests::LeakScan
// (any run of 8 of a value's bytes, its hex or its base64) finding one in an answer is a leak and never chance.
#include "app/broker/json.h"
#include "app/broker/mcp_server.h"
#include "app/broker/policy.h"
#include "app/broker/ssh_github.h"
#include "tests/check.h"
#include "tests/leak_scan.h"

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

// Made up, on disjoint alphabets: q z x v j w 7 9; m f b n g t 3 5; and a PEM-shaped value of k d l r h 0 2 with its
// BEGIN and END lines, several lines long.
constexpr const char* kPush = "qzxvjw79wjvxzq97zqxjvw97";
constexpr const char* kOther = "mfbngt35tgnbfm53";
constexpr const char* kPem = "-----BEGIN DKLR HDR-----\nkdlr02khdlr20dkhlr02rk\nhrdk20lkdrh02lkr\n-----END DKLR HDR-----\n";
// Two that start and end with the same bytes: a PEM with no last newline (a c e i o p s u y 1 4 6 8 and its upper-case
// header), and a token of W Q Y Z X F V J M, first and last W.
constexpr const char* kPemNoNewline = "-----OPEN CAPS-----\nacio14pseyua\nuoi86ca8yespa4\n-----SHUT CAPS-----";
constexpr const char* kToken = "WQYZXFVJMQZW";

BrokerDirectory fixture_directory(const std::string& bin_dir) {
    BrokerDirectory d;
    d.nova_bin_dir = bin_dir;
    d.enable_host_nova_bridge = true;
    d.raw_secrets_for_tests["PUSH_KEY"] = kPush;
    d.raw_secrets_for_tests["OTHER"] = kOther;
    d.raw_secrets_for_tests["PEM_KEY"] = kPem;
    d.raw_secrets_for_tests["PEM_BARE"] = kPemNoNewline;
    d.raw_secrets_for_tests["TOKEN"] = kToken;
    return d;
}

using nexus::test::LeakScan;

// None of an answer's text gives `value` away.
bool leaks(const std::string& text, const char* value) { return LeakScan(value).in(text); }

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
        // Room for an answer of two whole captures (2 x 4 MiB, escaped): the parser's default is 1 MiB.
        if (!parse_json(reply, doc, why, false, 4 * kHostRunnerMaxCapture)) return reply;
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
    b.runner.next.stdout_text = std::string("push with ") + kPush + " ok\n";
    b.runner.next.stderr_text = std::string("warning: ") + kPush + " seen\n";
    bool err = true;
    const std::string out = b.call(admin_ai(), "nexus_fleet",
                                   R"({"action":"security-check","args":["--","-l","uptime"],"secrets":["PUSH_KEY","PUSH_KEY"]})",
                                   err);
    CHECK(!err);
    CHECK(out == "Exit 0\npush with <PUSH_KEY> ok\nwarning: <PUSH_KEY> seen\n");
    CHECK(!leaks(out, kPush));
    CHECK(b.runner.specs.size() == 1);
    if (b.runner.specs.size() == 1) {
        const CommandSpec& spec = b.runner.specs.back();
        CHECK((spec.argv == std::vector<std::string>{"/opt/nova/bin/nova-fleet", "security-check", "--", "-l", "uptime"}));
        CHECK(has(spec.env, std::string("PUSH_KEY=") + kPush));
        CHECK(count_prefix(spec.env, "PUSH_KEY=") == 1);
        // Only the names asked for.
        CHECK(count_prefix(spec.env, "OTHER=") == 0);
        CHECK(count_prefix(spec.env, "PEM_KEY=") == 0);
    }
    // Registered with the broker's redactor, as nexus_secrets exec registers what it hands.
    CHECK(b.redactor.redact(std::string("x ") + kPush + " y") == "x <REDACTED> y");
    // A read verb (plays) is a change once it names secrets; with none it is still a read.
    CHECK(!b.policy->writes.empty() && b.policy->writes.back());
    (void)b.call(admin_ai(), "nexus_fleet", R"({"action":"plays","secrets":["PUSH_KEY"]})", err);
    CHECK(!err && !b.policy->writes.empty() && b.policy->writes.back());
    const std::string unnamed = b.call(admin_ai(), "nexus_fleet", R"({"action":"plays"})", err);
    CHECK(!err && !b.policy->writes.empty() && !b.policy->writes.back());
    // Not named this time, so not masked by name; the redactor that holds it since still keeps it out of the answer.
    CHECK(!leaks(unnamed, kPush) && contains(unnamed, "<REDACTED>"));
    if (b.runner.specs.size() == 3) CHECK(count_prefix(b.runner.specs.back().env, "PUSH_KEY=") == 0);
    // An empty list hands nothing and changes nothing.
    (void)b.call(admin_ai(), "nexus_fleet", R"({"action":"plays","secrets":[]})", err);
    CHECK(!err && !b.policy->writes.empty() && !b.policy->writes.back());
}

// TestSecretsNeedTheExecGrantAndPlainNames, the grant half: an AI without the admin mark needs the play's own grant and
// secrets.exec, and its sub-agents are handed none. Nothing runs.
void test_secrets_are_scoped_as_exec() {
    Bridge b;
    bool err = false;
    std::string out = b.call(plain_ai(), "nexus_fleet", R"({"action":"health","secrets":["PUSH_KEY"]})", err);
    CHECK(err && contains(out, "fleet.run"));
    CallerContext child = admin_ai();
    child.is_child = true;
    child.session_id = "sess-adm-child";
    CallerContext plain_child = plain_ai();
    plain_child.is_child = true;
    out = b.call(plain_child, "nexus_fleet", R"({"action":"plays","secrets":["PUSH_KEY"]})", err);
    CHECK(err && contains(out, "v2-secrets-exec-scope"));
    CHECK(b.runner.specs.empty());
    // The admin's child is handed none either (v2's own rule: no helper with a password is started for a child), in one
    // answer for a name that is stored and one that is not.
    for (const char* name : {"PUSH_KEY", "NOT_STORED"}) {
        out = b.call(child, "nexus_fleet", std::string(R"({"action":"plays","secrets":[")") + name + "\"]}", err);
        CHECK(err && contains(out, "a sub-agent's play is handed no secrets"));
    }
    CHECK(b.runner.specs.empty());
    // The same AI without secrets is answered as before.
    (void)b.call(plain_ai(), "nexus_fleet", R"({"action":"plays"})", err);
    CHECK(!err && b.runner.specs.size() == 1);
}

#if !defined(_WIN32)  // the grants file is read on POSIX only
// The grants decide for an AI without the admin mark, as in v1: with both its play is handed what it names; with one of
// them it is refused, by the name of the other. A sub-agent of the same AI is handed nothing.
void test_the_grants_decide_for_other_ais() {
    std::error_code ec;
    const std::filesystem::path server = std::filesystem::current_path() / "fleet-secrets-grants";
    std::filesystem::remove_all(server, ec);
    std::filesystem::create_directories(server);
    (void)::chmod(server.c_str(), 0700);
    const std::string play = R"({"action":"security-check","secrets":["PUSH_KEY"]})";
    struct Case { const char* grants; const char* refused_by; };
    for (const Case& c : {Case{"emma secrets.exec\n", "fleet.run"}, Case{"emma fleet.run\n", "secrets.exec"},
                          Case{"emma fleet.run\nemma secrets.exec-name.OTHER\n", "secrets.exec"},
                          Case{"rowan fleet.run\nrowan secrets.exec\n", "fleet.run"},
                          Case{"emma fleet.run\nemma secrets.exec\n", nullptr},
                          Case{"emma fleet.run\nemma secrets.exec-name.PUSH_KEY\n", nullptr}}) {
        std::ofstream(server / "tool-grants", std::ios::trunc) << c.grants;
        (void)::chmod((server / "tool-grants").c_str(), 0600);
        BrokerDirectory dir = fixture_directory("/opt/nova/bin");
        dir.server_dir = server.string();
        Bridge b(std::move(dir));
        bool err = false;
        std::string out = b.call(plain_ai(), "nexus_fleet", play, err);
        if (c.refused_by != nullptr) {
            CHECK(err && contains(out, c.refused_by) && b.runner.specs.empty());
        } else {
            CHECK(!err && b.runner.specs.size() == 1 && has(b.runner.specs.back().env, std::string("PUSH_KEY=") + kPush));
        }
        const std::size_t ran = b.runner.specs.size();
        CallerContext child = plain_ai();
        child.is_child = true;
        out = b.call(child, "nexus_fleet", play, err);
        CHECK(err && !leaks(out, kPush) && b.runner.specs.size() == ran);
    }
    std::filesystem::remove_all(server, ec);
}
#endif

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
    CHECK(!leaks(out, kPush));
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

    // Overlapping occurrences are merged into one mark: no part of either value shows. A run of two values reads
    // <SECRETS>; one value overlapping itself keeps its name; values that only touch keep a mark each.
    CHECK(mask_handed_secrets("xabcd", {{"A", "xab"}, {"B", "abcd"}}) == "<SECRETS>");
    CHECK(mask_handed_secrets("1 xabcd 2", {{"A", "xab"}, {"B", "abcd"}}) == "1 <SECRETS> 2");
    CHECK(mask_handed_secrets("aaa", {{"V", "aa"}}) == "<V>");
    CHECK(mask_handed_secrets("baaaab", {{"V", "aa"}}) == "b<V>b");
    CHECK(mask_handed_secrets("abcdxab", {{"A", "xab"}, {"B", "abcd"}}) == "<B><A>");
    // A short value overlapping the start of a long one leaves none of the long one (longest-first used to leave 1
    // byte, first-start 28).
    const std::string longv = "abcdefghijklmnopqrstuvwxyz0123";  // 30 bytes
    // 3 bytes over its first byte, then over its last two.
    CHECK(mask_handed_secrets("<<Z" + longv + ">>", {{"S", "Zab"}, {"L", longv}}) == "<<<SECRETS>>>");
    CHECK(mask_handed_secrets("<<" + longv + "Z>>", {{"S", "23Z"}, {"L", longv}}) == "<<<SECRETS>>>");
    // The redactor merges overlaps the same way.
    DefaultSecretRedactor red;
    red.register_secret("xab");
    red.register_secret("abcd");
    CHECK(red.redact("[xabcd]") == "[<REDACTED>]");
    red.register_secret("abcd");  // already held: the copy is wiped, nothing doubled
    CHECK(red.redact("abcd abcd") == "<REDACTED> <REDACTED>");
    // Many matches stay cheap: a 1 MiB run of one value's matches is masked whole.
    std::string many;
    for (int i = 0; i < 1 << 17; ++i) many += "s3cret!!";
    const std::string masked_many = mask_handed_secrets(many, values);
    CHECK(masked_many.size() == (std::size_t{1} << 17) * std::string("<K>!!").size());

    // Through the tool: three values on disjoint alphabets, one of them several lines (a PEM), each back as its name.
    Bridge b;
    b.runner.next.stdout_text = std::string("a ") + kPush + " b " + kOther + "\nkey:\n" + kPem + "done\n";
    b.runner.next.stderr_text = std::string("again ") + kPem;
    bool err = true;
    const std::string out = b.call(admin_ai(), "nexus_fleet",
                                   R"({"action":"security-check","secrets":["PUSH_KEY","OTHER","PEM_KEY"]})", err);
    CHECK(!err && out == "Exit 0\na <PUSH_KEY> b <OTHER>\nkey:\n<PEM_KEY>done\nagain <PEM_KEY>");
    CHECK(!leaks(out, kPush) && !leaks(out, kOther) && !leaks(out, kPem));
    // And a spawn error that quoted a value.
    b.runner.next = CommandOutput{};
    b.runner.next.spawn_error = std::string("could not start with ") + kPem;
    const std::string spawn = b.call(admin_ai(), "nexus_fleet", R"({"action":"security-check","secrets":["PEM_KEY"]})", err);
    CHECK(err && contains(spawn, "<PEM_KEY>") && !leaks(spawn, kPem));
}

// HostProcessRunner keeps at most kHostRunnerMaxCapture of a stream: when the cut falls inside a value, the part
// before it is not the whole value and masking cannot see it, so the tail is dropped instead of shown.
void test_a_value_cut_at_the_cap_is_not_shown() {
    const std::string push(kPush);
    for (const std::size_t kept : {std::size_t{1}, std::size_t{8}, push.size() - 1}) {
        Bridge b;
        b.runner.next.stdout_text = std::string(kHostRunnerMaxCapture - kept, '.') + push.substr(0, kept);
        b.runner.next.stderr_text = std::string(kHostRunnerMaxCapture - kept, ',') + push.substr(0, kept);
        bool err = true;
        const std::string out =
            b.call(admin_ai(), "nexus_fleet", R"({"action":"security-check","secrets":["PUSH_KEY"]})", err);
        CHECK(!err);
        CHECK(!leaks(out, kPush));
        // The first byte of the value (q) is in no other text here: none of it is left.
        CHECK(out.find('q') == std::string::npos);
        CHECK(out.size() == std::string("Exit 0\n").size() + 2 * (kHostRunnerMaxCapture - kept) + 1);
    }
    // A value that starts and ends with the same bytes, ending exactly at the cap: it is masked whole first, so the
    // rule for a cut tail (which would match its last bytes against its own start) finds only its mark there.
    for (const char* value : {kPemNoNewline, kToken}) {
        const std::string v(value);
        const char* name = value == kToken ? "TOKEN" : "PEM_BARE";
        Bridge b;
        b.runner.next.stdout_text = std::string(kHostRunnerMaxCapture - v.size(), '.') + v;
        bool err = true;
        const std::string out = b.call(admin_ai(), "nexus_fleet",
                                       std::string(R"({"action":"security-check","secrets":[")") + name + "\"]}", err);
        CHECK(!err && !leaks(out, value));
        CHECK(out == "Exit 0\n" + std::string(kHostRunnerMaxCapture - v.size(), '.') + "<" + name + ">");
    }
    // A multi-line value cut on its second line.
    const std::string pem(kPem);
    Bridge b;
    b.runner.next.stdout_text = std::string(kHostRunnerMaxCapture - 30, '.') + pem.substr(0, 30);
    bool err = true;
    const std::string out = b.call(admin_ai(), "nexus_fleet", R"({"action":"security-check","secrets":["PEM_KEY"]})", err);
    CHECK(!err && !leaks(out, kPem) && out == "Exit 0\n" + std::string(kHostRunnerMaxCapture - 30, '.'));
    // The helper itself: the longest tail that starts a value goes; a whole value at the end is masking's, and a text
    // ending in no value's start is kept.
    const std::vector<std::pair<std::string, std::string>> one = {{"PEM_KEY", pem}};
    std::string tail = "ends in -----";
    drop_cut_value_tail(tail, one);
    CHECK(tail == "ends in ");
    std::string whole = "ends in " + pem;
    drop_cut_value_tail(whole, one);
    CHECK(whole == "ends in " + pem);
    std::string plain = "no value here";
    drop_cut_value_tail(plain, one);
    CHECK(plain == "no value here");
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
// values it was handed, a multi-line one too, and then runs its stderr past the cap partway into a value; the answer
// carries <PUSH_KEY> and <PEM_KEY>, never a value or part of one.
void test_functional_stand_in_play_reads_its_secret(const std::string& work) {
    namespace fs = std::filesystem;
    const fs::path bin = fs::path(work) / "bin";
    fs::create_directories(bin);
    const fs::path script = bin / "nova-fleet";
    {
        std::ofstream f(script);
        // The values, then (on fd 2) a run that ends exactly at the runner's cap partway into the push key.
        f << "#!/bin/sh\nprintf 'play %s got [%s] and\\n%s' \"$1\" \"$PUSH_KEY\" \"$PEM_KEY\"\n"
          << "head -c " << (kHostRunnerMaxCapture - 10) << " /dev/zero | tr '\\000' '.' >&2\n"
          << "printf '%s' \"$PUSH_KEY\" >&2\n";
    }
    ::chmod(script.c_str(), 0700);
    HostProcessRunner real;
    Bridge b(fixture_directory(bin.string()), &real);
    bool err = true;
    const std::string out =
        b.call(admin_ai(), "nexus_fleet", R"({"action":"security-check","secrets":["PUSH_KEY","PEM_KEY"]})", err);
    CHECK(!err);
    CHECK(out.rfind("Exit 0\nplay security-check got [<PUSH_KEY>] and\n<PEM_KEY>\n", 0) == 0);
    CHECK(!leaks(out, kPush) && !leaks(out, kPem));
    // stderr was cut at the cap 10 bytes into the push key: those 10 bytes are dropped, the dots kept.
    CHECK(out.size() == std::string("Exit 0\nplay security-check got [<PUSH_KEY>] and\n<PEM_KEY>\n").size() +
                            (kHostRunnerMaxCapture - 10));
    CHECK(out.find('q') == std::string::npos);
}
#endif

}  // namespace

int main(int argc, char** argv) {
    const bool functional = argc > 1 && std::strcmp(argv[1], "functional") == 0;
    if (!functional) {
        test_a_play_is_handed_the_secrets_it_names();
        test_secrets_are_scoped_as_exec();
#if !defined(_WIN32)
        test_the_grants_decide_for_other_ais();
#endif
        test_secret_names_are_plain_and_bounded();
        test_secrets_only_on_nexus_fleet();
        test_a_missing_secret_is_named_and_nothing_runs();
        test_mask_longest_first();
        test_a_value_cut_at_the_cap_is_not_shown();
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

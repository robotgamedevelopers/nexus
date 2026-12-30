// v1-parity behaviour test for nexus_reserve: drives v2's MCP surface (McpServer::handle_json, tools/call) with the
// fixture tests/fixtures/v1-parity/reserve/cases.json, v1's own answers (main 01058c7a, tools/reserve), and compares
// each step's isError and text byte for byte. No sockets, no network, no real time: the clock is the fixture's
// (BrokerConfig::clock_ms, Unix milliseconds) and every process goes to a fake runner that answers the fixture's
// command and refuses anything else.
//
// The seams, decided here and nowhere else (see the fixture's README, "The v2 seams"):
//   - clock: BrokerConfig::clock_ms gives Unix time in ms; the reserve port reads "now" from it (seconds = ms / 1000).
//   - state: the server's state dir is the parent of BrokerDirectory::ai_work_root_base (v2: "<state_dir>/work");
//     the operator's tool-grants file is <state>/tool-grants, v1's format ("<ai> reserve.set" lines, mode 0600).
//   - project: run and sandbox run in the caller's own work dir, <ai_work_root_base>/<ai>.
//   - processes: BrokerConfig::process_runner. The command is recognised by its argv after a "--"; a wall "check"
//     (argv ending in "check") answers "backend=landlock abi=6"; anything else is refused and reported.
// Expected on v2 at e7a726da4: FAIL (nexus_reserve is a nova-reserve bridge there that takes action/args only).
#include "app/broker/json.h"
#include "app/broker/mcp_server.h"
#include "app/broker/traits.h"
#include "../common/v1_check.h"

#include <cstdint>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <map>
#include <random>
#include <sstream>
#include <string>
#include <system_error>
#include <vector>
#if !defined(_WIN32)
#include <sys/stat.h>
#endif

#ifndef NEXUS_RESERVE_PARITY_FIXTURE
#define NEXUS_RESERVE_PARITY_FIXTURE "tests/fixtures/v1-parity/reserve/cases.json"
#endif

namespace {

namespace fs = std::filesystem;
using namespace nexus::app::broker;

const std::string kOwner = "parity-owner";

struct Process {
    std::vector<std::string> argv;
    int exit = 0;
    std::string output;
};

// Answers the fixture's command, a wall check, and nothing else.
class FixtureRunner final : public ProcessRunner {
public:
    const Process* expected = nullptr;
    int command_runs = 0;
    std::vector<std::string> unexpected;

    CommandOutput run(const CommandSpec& spec, int, std::string_view) override {
        std::vector<std::string> all;
        all.push_back(spec.program);
        all.insert(all.end(), spec.argv.begin(), spec.argv.end());
        CommandOutput out;
        if (expected != nullptr && ends_with_command(all, expected->argv)) {
            ++command_runs;
            out.exit_code = expected->exit;
            out.stdout_text = expected->output;
            return out;
        }
        if (!all.empty() && all.back() == "check") {
            out.exit_code = 0;
            out.stdout_text = "backend=landlock abi=6\n";
            return out;
        }
        std::string line = spec.program;
        for (const auto& a : spec.argv) line += " " + a;
        unexpected.push_back(line);
        out.spawn_error = "reserve parity: no process expected here: " + line;
        return out;
    }

private:
    static bool ends_with_command(const std::vector<std::string>& all, const std::vector<std::string>& argv) {
        if (argv.empty() || all.size() < argv.size() + 1) return false;
        const std::size_t at = all.size() - argv.size();
        if (all[at - 1] != "--") return false;
        for (std::size_t i = 0; i < argv.size(); ++i) {
            if (all[at + i] != argv[i]) return false;
        }
        return true;
    }
};

struct Fixture {
    JsonValue doc;
    std::int64_t start = 0;
    std::string pool;
};

std::string read_file(const std::string& path) {
    std::ifstream in(path, std::ios::binary);
    std::ostringstream ss;
    ss << in.rdbuf();
    return ss.str();
}

std::string str_of(const JsonValue* v) { return v != nullptr && v->is_string() ? v->string_val : std::string(); }

// Replaces each {{lease:X}} in every string of `v` with the token bound to X (empty when unbound).
JsonValue bind_args(const JsonValue& v, const std::map<std::string, std::string>& leases) {
    if (v.is_string()) {
        std::string s = v.string_val;
        const std::string open = "{{lease:";
        for (std::size_t p = s.find(open); p != std::string::npos; p = s.find(open, p)) {
            const std::size_t close = s.find("}}", p);
            if (close == std::string::npos) break;
            const std::string key = s.substr(p + open.size(), close - p - open.size());
            const auto it = leases.find(key);
            const std::string token = it != leases.end() ? it->second : std::string();
            s.replace(p, close + 2 - p, token);
            p += token.size();
        }
        return JsonValue::make_string(s);
    }
    if (v.is_array()) {
        JsonValue out = JsonValue::make_array();
        for (const auto& item : v.array_val) out.array_val.push_back(bind_args(item, leases));
        return out;
    }
    if (v.is_object()) {
        JsonValue out = JsonValue::make_object();
        for (const auto& kv : v.object_val) out.set(kv.first, bind_args(kv.second, leases));
        return out;
    }
    return v;
}

bool is_hex32(const std::string& s, std::size_t at) {
    if (s.size() < at + 32) return false;
    for (std::size_t i = at; i < at + 32; ++i) {
        const char c = s[i];
        if (!((c >= '0' && c <= '9') || (c >= 'a' && c <= 'f'))) return false;
    }
    return true;
}

// Compares `got` with the fixture's `want`, expanding placeholders and binding each first {{lease:X}}.
bool match(const std::string& want, const std::string& got, const Fixture& f, const std::string& grants,
           std::map<std::string, std::string>& leases, std::string& why) {
    std::size_t w = 0, g = 0;
    while (w < want.size()) {
        const std::size_t open = want.find("{{", w);
        const std::size_t lit_end = open == std::string::npos ? want.size() : open;
        const std::string lit = want.substr(w, lit_end - w);
        if (got.compare(g, lit.size(), lit) != 0) {
            why = "text differs at byte " + std::to_string(g);
            return false;
        }
        g += lit.size();
        if (open == std::string::npos) break;
        const std::size_t close = want.find("}}", open);
        const std::string name = want.substr(open + 2, close - open - 2);
        std::string value;
        if (name == "pool") {
            value = f.pool;
        } else if (name == "grants") {
            value = grants;
        } else if (name.rfind("t+", 0) == 0) {
            value = std::to_string(f.start + std::stoll(name.substr(2)));
        } else if (name.rfind("lease:", 0) == 0) {
            const std::string key = name.substr(6);
            const auto it = leases.find(key);
            if (it != leases.end()) {
                value = it->second;
            } else if (is_hex32(got, g)) {
                value = got.substr(g, 32);
                leases[key] = value;
            } else {
                why = "no 32-hex lease token for " + key + " at byte " + std::to_string(g);
                return false;
            }
        }
        if (got.compare(g, value.size(), value) != 0) {
            why = "{{" + name + "}} differs at byte " + std::to_string(g);
            return false;
        }
        g += value.size();
        w = close + 2;
    }
    if (g != got.size()) {
        why = "extra text from byte " + std::to_string(g);
        return false;
    }
    return true;
}

}  // namespace

int main(int argc, char** argv) {
    v1p::card("v1_parity_reserve");
    // nexus_reserve is not v1s helper; scripted commands still do not match (row 1.5).
    v1p::expected_fail({
        {"status-empty-host", "nexus_reserve is not v1s helper"},
        {"acquire-renew-release", "nexus_reserve is not v1s helper"},
        {"expiry", "nexus_reserve is not v1s helper"},
        {"argument-errors", "nexus_reserve is not v1s helper"},
        {"set-refused-without-grant", "nexus_reserve is not v1s helper"},
        {"set-with-grant", "nexus_reserve is not v1s helper"},
        {"slots-and-exclusive", "nexus_reserve is not v1s helper"},
        {"run-and-sandbox", "nexus_reserve is not v1s helper"},
        {"run-slots-and-exclusive", "nexus_reserve is not v1s helper"},
    });
    {
    const std::string path = argc > 1 ? argv[1] : NEXUS_RESERVE_PARITY_FIXTURE;
    Fixture f;
    std::string why;
    SETUP(parse_json(read_file(path), f.doc, why) && f.doc.is_object(),
          "reserve parity: cannot read fixture " + path + ": " + why);
    if (const JsonValue* clock = f.doc.find("clock")) clock->get_int("start_unix", f.start);
    f.pool = str_of(f.doc.find("pool"));
    const JsonValue* callers = f.doc.find("callers");
    const JsonValue* scenarios = f.doc.find("scenarios");
    SETUP(callers != nullptr && scenarios != nullptr && scenarios->is_array(),
          "reserve parity: fixture lacks callers or scenarios");

    std::error_code ec;
    const fs::path base = fs::weakly_canonical(fs::temp_directory_path(ec)) /
                          ("nexus-reserve-parity-" + std::to_string(std::random_device{}()));
    int request_id = 0;

    for (const auto& sc : scenarios->array_val) {
        const std::string name = str_of(sc.find("name"));
        v1p::Case kase(name);
        const fs::path state = base / name / "state";
        const fs::path work = state / "work";
        fs::create_directories(work, ec);
        const std::string grants = (state / "tool-grants").string();
        if (const JsonValue* lines = sc.find("grants")) {
            std::ofstream out(grants, std::ios::binary);
            for (const auto& l : lines->array_val) out << l.string_val << "\n";
            out.close();
#if !defined(_WIN32)
            ::chmod(grants.c_str(), 0600);
#endif
        }
        for (const auto& kv : callers->object_val) fs::create_directories(work / str_of(kv.second.find("ai")), ec);

        FixtureRunner runner;
        std::int64_t now = f.start;
        BrokerConfig config;
        config.directory.owner = kOwner;
        config.directory.ai_work_root_base = work.string();
        config.directory.enable_host_nova_bridge = true;
        config.directory.nova_bin_dir = NEXUS_V1_PARITY_RESERVE_BIN;
        config.process_runner = &runner;
        config.clock_ms = [&now] { return static_cast<std::uint64_t>(now) * 1000u; };
        config.enforce_peer_uid = false;
        McpServer server(config);

        std::map<std::string, std::string> leases;
        int index = 0;
        for (const auto& st : sc.find("steps")->array_val) {
            ++index;
            std::int64_t at = 0;
            if (st.get_int("at", at)) now = f.start + at;
            const JsonValue* who = callers->find(str_of(st.find("as")));
            CallerContext caller;
            caller.ai_name = str_of(who->find("ai"));
            caller.owner = kOwner;
            caller.workspace_org = "robotgamedevelopers";
            caller.session_id = str_of(who->find("session"));

            Process process;
            runner.expected = nullptr;
            runner.command_runs = 0;
            runner.unexpected.clear();
            if (const JsonValue* p = st.find("process")) {
                for (const auto& a : p->find("argv")->array_val) process.argv.push_back(a.string_val);
                std::int64_t code = 0;
                p->get_int("exit", code);
                process.exit = static_cast<int>(code);
                process.output = str_of(p->find("output"));
                runner.expected = &process;
            }

            JsonValue params = JsonValue::make_object();
            params.set("name", JsonValue::make_string("nexus_reserve"));
            params.set("arguments", bind_args(*st.find("args"), leases));
            JsonValue req = JsonValue::make_object();
            req.set("jsonrpc", JsonValue::make_string("2.0"));
            req.set("id", JsonValue::make_int(++request_id));
            req.set("method", JsonValue::make_string("tools/call"));
            req.set("params", std::move(params));
            const std::string args_text = dump_json(*st.find("args"));
            const std::string reply = server.handle_json(caller, dump_json(req));

            const JsonValue* expect = st.find("expect");
            bool want_error = false;
            expect->get_bool("isError", want_error);
            const std::string want_text = str_of(expect->find("text"));

            std::vector<std::string> problems;
            JsonValue resp;
            std::string perr;
            bool got_error = false;
            std::string got_text;
            if (!parse_json(reply, resp, perr) || !resp.is_object()) {
                problems.push_back("unparseable reply: " + reply);
            } else if (const JsonValue* e = resp.find("error")) {
                problems.push_back("JSON-RPC error, not a tool result: " + str_of(e->find("message")));
            } else if (const JsonValue* r = resp.find("result")) {
                r->get_bool("isError", got_error);
                const JsonValue* content = r->find("content");
                if (content != nullptr && content->is_array() && !content->array_val.empty())
                    got_text = str_of(content->array_val.front().find("text"));
                if (got_error != want_error)
                    problems.push_back(std::string("isError ") + (got_error ? "true" : "false") + ", want " +
                                       (want_error ? "true" : "false"));
                std::string mwhy;
                if (!match(want_text, got_text, f, grants, leases, mwhy)) problems.push_back(mwhy);
            } else {
                problems.push_back("reply has neither result nor error: " + reply);
            }
            bool ran_wanted = false;
            if (st.get_bool("ran", ran_wanted)) {
                if (ran_wanted && runner.command_runs != 1)
                    problems.push_back("the command ran " + std::to_string(runner.command_runs) + " times, want once");
                if (!ran_wanted && runner.command_runs != 0) problems.push_back("the command ran; it must not");
            }
            for (const auto& u : runner.unexpected) problems.push_back("unexpected process: " + u);

            std::string detail = "step " + std::to_string(index) + " (" + caller.ai_name + " " + args_text + ")";
            for (const auto& p : problems) detail += "\n  - " + p;
            detail += std::string("\n  want isError=") + (want_error ? "true" : "false") +
                      " text=" + dump_json(JsonValue::make_string(want_text)) + "\n  got  isError=" +
                      (got_error ? "true" : "false") + " text=" + dump_json(JsonValue::make_string(got_text));
            CHECK_V1(problems.empty(), detail);
        }
    }
    fs::remove_all(base, ec);
    }  // every scenario's server and directory are gone here, before finish()
    return v1p::finish();
}

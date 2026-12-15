// v1's shared driver case tests, ported to v2's C++ drivers (card c-drivers-py).
//
// The corpora are v1's, unchanged: tests/driver/health_cases.json and tests/driver/subagent_limit_cases.json, which
// drivers/rpc/test_health_cases.py and drivers/rpc/test_subagent_limit_cases.py answer for v1's Python driver (and
// drivers/claude/test/unit/{health,subagent-limit}-cases.test.ts for v1's Claude driver). Only the imports and the
// fixtures are rewritten: nexus_rpc.health.health_text is app/drivers meter.h health_text, nexus_rpc.subagent_limit's
// apply is build_launch_spec, and v1's test_driver.HARNESSES is v2's Harness enum. v2 runs every harness, Claude
// among them, in this one C++ library, so no case is "answered elsewhere": each is answered here.
//
// Unit tests: no process, socket, network or real time; the only file read is the corpus.

#include "json.h"
#include "meter.h"
#include "status.h"
#include "wall_spec.h"

#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <iterator>
#include <map>
#include <optional>
#include <set>
#include <string>
#include <utility>
#include <vector>

#ifndef NEXUS_DRIVER_CASES_DIR
#error "NEXUS_DRIVER_CASES_DIR must name tests/driver (set by app/drivers/tests/CMakeLists.txt)"
#endif

namespace {

using namespace nexus::app::drivers;

int g_checks = 0;
int g_failures = 0;

void check_at(bool ok, const char* expr, const std::string& where, int line) {
    ++g_checks;
    if (!ok) {
        ++g_failures;
        std::fprintf(stderr, "CHECK FAILED at line %d (%s): %s\n", line, where.c_str(), expr);
    }
}

#define CHECK_IN(where, expr) check_at(static_cast<bool>(expr), #expr, (where), __LINE__)

JsonValue load_corpus(const char* name) {
    const std::string path = std::string(NEXUS_DRIVER_CASES_DIR) + "/" + name;
    std::ifstream in(path, std::ios::binary);
    if (!in) {
        std::fprintf(stderr, "cannot read corpus %s\n", path.c_str());
        std::exit(1);
    }
    const std::string text((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
    JsonValue doc;
    if (!parse_json(text, doc).is_ok() || !doc.get("cases") || !doc.get("cases")->as_array()) {
        std::fprintf(stderr, "corpus %s is not a {\"cases\": [...]} document\n", path.c_str());
        std::exit(1);
    }
    return doc;
}

const JsonValue::Array& cases_of(const JsonValue& doc) { return *doc.get("cases")->as_array(); }

std::string str_of(const JsonValue& v, std::string_view key) { return v.get_str(key).value_or(std::string()); }

// v1's test_driver.HARNESSES plus the Claude driver's: v2's Harness enum, its test stand-in (Mock) left out.
std::set<std::string> v2_harnesses() {
    std::set<std::string> out;
    for (Harness h : {Harness::Claude, Harness::Codex, Harness::Antigravity, Harness::Grok, Harness::Muse}) {
        out.insert(std::string(harness_name(h)));
    }
    return out;
}

// test_*_cases.py test_every_harness_has_a_case_and_every_case_a_driver: a harness with no case, or a case no driver
// answers, fails.
void every_harness_has_a_case_and_every_case_a_driver(const JsonValue& doc, const char* corpus) {
    std::set<std::string> named;
    for (const auto& c : cases_of(doc)) {
        const std::string h = str_of(c, "harness");
        named.insert(h);
        CHECK_IN(std::string(corpus) + ": " + str_of(c, "name"), parse_harness(h).has_value() && h != "mock");
    }
    CHECK_IN(corpus, named == v2_harnesses());
}

// ---- tests/driver/health_cases.json (drivers/rpc/test_health_cases.py) --------------------------------------------

HealthBusStatus bus_of(const JsonValue& bus) {
    HealthBusStatus out;
    const std::string kind = str_of(bus, "kind");
    if (kind == "query") {
        out.kind = HealthBusStatus::Kind::Query;
    } else if (kind == "native") {
        out.kind = HealthBusStatus::Kind::Native;
    } else if (kind == "sender") {
        out.kind = HealthBusStatus::Kind::Sender;
    } else {
        out.kind = HealthBusStatus::Kind::None;
    }
    out.error = bus.get_bool("error").value_or(false);
    out.text = str_of(bus, "text");
    return out;
}

// v1's SessionMeter fixture (set_context, set_total_tokens, set_cost, record_quota), as v2's plain struct.
std::optional<SessionMeter> meter_of(const JsonValue* m) {
    if (m == nullptr || !m->is_object()) return std::nullopt;
    SessionMeter out;
    if (auto v = m->get_u64("context_used")) out.context_used = *v;
    if (auto v = m->get_u64("context_window")) out.context_window = *v;
    if (const JsonValue* t = m->get("tokens"); t != nullptr && t->is_object()) {
        MeterTokens tok;
        tok.input = t->get_u64("input").value_or(0);
        tok.output = t->get_u64("output").value_or(0);
        if (auto v = t->get_u64("cached_read")) tok.cached_read = *v;
        if (auto v = t->get_u64("cached_write")) tok.cached_write = *v;
        out.tokens = tok;
    }
    if (auto v = m->get_double("cost_usd")) out.cost_usd = *v;
    if (const JsonValue* q = m->get("quota"); q != nullptr && q->as_array() != nullptr) {
        for (const auto& row : *q->as_array()) {
            MeterQuota mq;
            mq.minutes = static_cast<unsigned>(row.get_u64("minutes").value_or(0));
            mq.used_percent = row.get_double("used_percent").value_or(0.0);
            mq.model = str_of(row, "model");
            out.quota.push_back(std::move(mq));
        }
    }
    return out;
}

std::vector<std::pair<std::string, std::string>> drops_of(const JsonValue* d) {
    std::vector<std::pair<std::string, std::string>> out;
    if (d == nullptr || d->as_array() == nullptr) return out;
    for (const auto& pair : *d->as_array()) {
        const auto* a = pair.as_array();
        if (a == nullptr || a->size() != 2 || !(*a)[0].is_string() || !(*a)[1].is_string()) {
            out.emplace_back("<malformed drop>", "");
            continue;
        }
        out.emplace_back(*(*a)[0].as_string(), *(*a)[1].as_string());
    }
    return out;
}

// test_health_cases.py test_the_answer_is_the_same_words_for_every_harness: every case, every harness, one function.
void health_cases() {
    const JsonValue doc = load_corpus("health_cases.json");
    every_harness_has_a_case_and_every_case_a_driver(doc, "health_cases.json");
    int answered = 0;
    for (const auto& c : cases_of(doc)) {
        const std::string name = "health_cases.json: " + str_of(c, "name");
        const JsonValue* bus = c.get("bus");
        CHECK_IN(name, bus != nullptr && bus->is_object());
        if (bus == nullptr) continue;
        const std::string said = health_text(drops_of(c.get("drops")), bus_of(*bus), str_of(c, "capacity"),
                                              meter_of(c.get("meter")));
        const std::string want = str_of(c, "answer");
        if (said != want) {
            std::fprintf(stderr, "%s\n  want: %s\n  said: %s\n", name.c_str(), want.c_str(), said.c_str());
        }
        CHECK_IN(name, said == want);
        ++answered;
    }
    CHECK_IN("health_cases.json", answered > 0);
    std::printf("  ran health_cases (%d cases)\n", answered);
}

// ---- tests/driver/subagent_limit_cases.json (drivers/rpc/test_subagent_limit_cases.py) ----------------------------

// The environment variables a harness may take its limit by (the corpus's env knobs). A harness given none of them
// must have none set by its launch.
const std::set<std::string>& env_knobs() {
    static const std::set<std::string> k = {"CLAUDE_CODE_MAX_CONCURRENT_SUBAGENTS", "GROK_MAX_CONCURRENT_SUBAGENTS"};
    return k;
}

// The command-line settings a harness may take its limit by (the corpus's argv knobs).
const std::vector<std::string>& arg_knobs() {
    static const std::vector<std::string> k = {"agents.max_concurrent_threads_per_session=",
                                               "agents.execution_capacity="};
    return k;
}

// Every "-c <knob>=<n>" pair of argv whose setting is a sub-agent limit, in order.
std::vector<std::string> limit_args(const std::vector<std::string>& argv) {
    std::vector<std::string> out;
    for (std::size_t i = 0; i + 1 < argv.size(); ++i) {
        if (argv[i] != "-c") continue;
        for (const auto& k : arg_knobs()) {
            if (argv[i + 1].rfind(k, 0) == 0) {
                out.push_back(argv[i]);
                out.push_back(argv[i + 1]);
            }
        }
    }
    return out;
}

// test_subagent_limit_cases.py test_every_case_of_this_drivers_harnesses: each harness's setting applied as the
// driver's start applies it. v1 called subagent_limit.apply(harness, n, command, env); v2's start is
// build_launch_spec, so the fixture is a launch (unwalled, as v1's bare command was) and the case's args are the
// limit's "-c" pair found in its argv, its env the limit's variables in its environment.
void subagent_limit_cases() {
    const JsonValue doc = load_corpus("subagent_limit_cases.json");
    every_harness_has_a_case_and_every_case_a_driver(doc, "subagent_limit_cases.json");
    // v1: self.assertEqual(CORPUS["default"], subagent_limit.DEFAULT).
    CHECK_IN("subagent_limit_cases.json default", doc.get_u64("default").value_or(0) == kDefaultMaxSubagents);
    int answered = 0;
    for (const auto& c : cases_of(doc)) {
        const std::string name = "subagent_limit_cases.json: " + str_of(c, "name");
        const auto h = parse_harness(str_of(c, "harness"));
        if (!h) continue;  // already failed by every_harness_has_a_case_and_every_case_a_driver
        HarnessLaunchOptions opts;
        opts.harness = *h;
        opts.binary = "/bin/harness";
        opts.account_home = "/h";
        opts.max_subagents = static_cast<unsigned>(c.get_u64("max_subagents").value_or(0));
        opts.base_env = {{"HOME", "/h"}};
        HarnessLaunchSpec spec;
        const Status s = build_launch_spec(opts, spec);
        CHECK_IN(name, s.is_ok());
        if (!s.is_ok()) continue;

        std::vector<std::string> want_args;
        if (const auto* a = c.get("args") ? c.get("args")->as_array() : nullptr) {
            for (const auto& v : *a) want_args.push_back(v.as_string() ? *v.as_string() : std::string());
        }
        const auto said_args = limit_args(spec.argv);
        CHECK_IN(name + " args", said_args == want_args);

        std::map<std::string, std::string> want_env;
        if (const auto* e = c.get("env") ? c.get("env")->as_object() : nullptr) {
            for (const auto& [k, v] : *e) want_env[k] = v.as_string() ? *v.as_string() : std::string();
        }
        std::map<std::string, std::string> said_env;
        for (const auto& k : env_knobs()) {
            if (auto it = spec.env.find(k); it != spec.env.end()) said_env[k] = it->second;
        }
        CHECK_IN(name + " env", said_env == want_env);

        // v1: subagent_limit.knob(harness) == case["knob"]. The knob is where the limit was found: an env
        // variable, an argv setting, or none.
        const JsonValue* knob = c.get("knob");
        if (knob != nullptr && knob->is_string()) {
            const std::string& k = *knob->as_string();
            const bool in_env = said_env.count(k) == 1;
            const bool in_args = said_args.size() == 2 && said_args[1].rfind(k + "=", 0) == 0;
            CHECK_IN(name + " knob", in_env != in_args);
        } else {
            CHECK_IN(name + " no knob", said_env.empty() && said_args.empty());
        }

        // v1 test_the_readout_names_the_limit_given, its Muse half: the capacity given is min(n + 1, 64).
        if (*h == Harness::Muse) {
            const unsigned n = opts.max_subagents;
            const unsigned want = (n + 1u) < 64u ? (n + 1u) : 64u;
            CHECK_IN(name + " muse capacity", muse_execution_capacity(n) == want);
            CHECK_IN(name + " muse capacity arg",
                     want_args == std::vector<std::string>({"-c", "agents.execution_capacity=" + std::to_string(want)}));
        }
        ++answered;
    }
    CHECK_IN("subagent_limit_cases.json", answered > 0);
    std::printf("  ran subagent_limit_cases (%d cases)\n", answered);
}

} // namespace

int main() {
    health_cases();
    subagent_limit_cases();
    if (g_failures > 0) {
        std::fprintf(stderr, "driver_cases_test: %d of %d checks failed\n", g_failures, g_checks);
        return 1;
    }
    std::printf("driver_cases_test: all %d checks passed\n", g_checks);
    return 0;
}

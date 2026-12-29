// The models a harness offers, by its account (model_catalog.cpp), as v1.0.80's drivers learn and name them
// (drivers/claude/src/discovery.ts and catalog.ts, tests/catalog.test.ts; drivers/rpc/nexus_rpc/catalog.py).
#include "adapters.h"
#include "json.h"
#include "sessions.h"
#include "store.h"

#include <cstdio>
#include <filesystem>
#include <memory>
#include <string>
#include <string_view>
#include <vector>

using namespace nexus::app::drivers;
namespace st = nexus::app::store;

static int g_checks = 0;
static int g_failed = 0;
#define CHECK(c)                                                                 \
    do {                                                                         \
        ++g_checks;                                                              \
        if (!(c)) {                                                              \
            ++g_failed;                                                          \
            std::fprintf(stderr, "%s:%d: FAILED: %s\n", __FILE__, __LINE__, #c); \
        }                                                                        \
    } while (0)

namespace {

// A catalog in one line: each model's name, then =value, ~family/context, >resolved, !default effort where it has them, and its
// levels in brackets.
std::string line_of(const HarnessCatalog* c) {
    if (c == nullptr) return "none";
    std::string out;
    for (const auto& m : c->models) {
        out += (out.empty() ? "" : " ") + m.id;
        if (!m.value.empty()) out += "=" + m.value;
        if (!m.family.empty()) out += "~" + m.family + "/" + m.context;
        if (!m.resolved.empty()) out += ">" + m.resolved;
        if (!m.default_effort.empty()) out += "!" + m.default_effort;
        out += "[";
        for (const auto& e : m.efforts) out += (out.back() == '[' ? "" : ",") + e;
        out += "]";
    }
    return out;
}

struct Rig {
    st::MemFs mem;
    std::unique_ptr<st::Store> store;
    MockProcessHost host;
    std::vector<std::string> lines;
    std::unique_ptr<DriverSessionManager> mgr;
    std::uint64_t now = 1000;
    // A room is written in the account's home, inside the test's own directory.
    const std::string home = (std::filesystem::current_path() / "model-catalog-test-home").string();

    explicit Rig(Harness harness, const std::string& account = "main") {
        host.set_reply_handler([this](std::string_view line) {
            lines.emplace_back(line);
            return std::vector<std::string>{};
        });
        std::filesystem::remove_all(home);
        std::filesystem::create_directories(home);
        std::filesystem::permissions(home, std::filesystem::perms::owner_all);
        CHECK(st::Store::open(mem, "catalog", st::OpenOptions{}, store).is_ok());
        open();
        add("1", harness, account);
        CHECK(mgr->start_driver("1").is_ok());
    }
    ~Rig() {
        std::error_code ignored;
        std::filesystem::remove_all(home, ignored);
    }
    void open() {
        mgr.reset();
        CHECK(DriverSessionManager::open(*store, host, "srv1", "/srv", mgr).is_ok());
        mgr->set_wall_wrapper([](const SessionConfig&, const HarnessLaunchOptions&, std::vector<std::string>& argv,
                                 std::vector<int>&) {
            argv.insert(argv.begin(), {"/test/wall-exec", "--"});
            return Status::ok();
        });
        mgr->set_admin_authority([](const std::string&) { return true; });
    }
    void add(const std::string& id, Harness harness, const std::string& account) {
        SessionConfig cfg;
        cfg.session_id = id;
        cfg.ai_name = "ada";
        cfg.harness = harness;
        cfg.account = account;
        cfg.binary = "/bin/driver";
        cfg.account_home = cfg.project_dir = home;
        CHECK(mgr->create_or_update_session(cfg).is_ok());
    }
    void say(const std::string& line) {
        host.enqueue_stdout_all(line);
        CHECK(mgr->poll_session("1", 0, ++now).is_ok());
    }
    // The id of the last request of this method, as it was written.
    std::string id_of(std::string_view method) const {
        for (auto it = lines.rbegin(); it != lines.rend(); ++it) {
            JsonValue doc;
            if (!parse_json(*it, doc).is_ok() || doc.get_str("method").value_or("") != method) continue;
            return doc.get("id") ? doc.get("id")->dump() : "";
        }
        return "none";
    }
    std::string known(Harness h, const std::string& account = "main") const { return line_of(mgr->catalog(h, account)); }
};

std::string claude_models(const std::string& rows, const std::string& id = "init-1") {
    return R"({"type":"control_response","response":{"subtype":"success","request_id":")" + id +
           R"(","response":{"models":[)" + rows + "]}}}";
}

constexpr char kFable[] =
    R"({"value":"default","resolvedModel":"claude-opus-5-6","displayName":"Default"},)"
    R"({"value":"claude-fable-5-2","resolvedModel":"claude-fable-5-2","displayName":"Fable","supportedEffortLevels":["low","high","no good"]},)"
    R"({"value":"claude-fable-5-2[1m]","resolvedModel":"claude-fable-5-2","displayName":"Fable","supportedEffortLevels":["low","max"]},)"
    R"({"value":"haiku","resolvedModel":"claude-haiku-4-5","displayName":"Haiku"},)"
    R"({"value":"???","resolvedModel":"","displayName":"?"})";

void test_claude() {
    Rig r(Harness::Claude);
    CHECK(r.known(Harness::Claude) == "none" && r.mgr->catalogs_version() == 0);
    r.say(claude_models(kFable, "stop-1"));             // not the answer to initialize
    CHECK(r.known(Harness::Claude) == "none");
    r.say(claude_models(kFable));
    // Clean names stay; the larger context takes the family's plain name; the two of one id are told apart by their context;
    // "default" and a row with no name to give are left out, as is a level that is none.
    CHECK(r.known(Harness::Claude) ==
          "claude-fable-5-2~fable/>claude-fable-5-2[low,high] "
          "fable=claude-fable-5-2[1m]~fable/1m>claude-fable-5-2[low,max] haiku>claude-haiku-4-5[]");
    CHECK(r.mgr->catalogs_version() == 1);
    r.say(claude_models(kFable));                       // the same again is no news
    CHECK(r.mgr->catalogs_version() == 1);
    CHECK(r.known(Harness::Claude, "other") == "none" && r.known(Harness::Codex) == "none");
    r.say(claude_models(""));                           // an answer with none keeps what was known
    CHECK(r.known(Harness::Claude) != "none");
    // It outlives the server.
    const std::string before = r.known(Harness::Claude);
    r.open();
    CHECK(r.known(Harness::Claude) == before);
    // Claude is given its own value for a name made for it, at a start and at a change; any other name as it is.
    CHECK(r.mgr->set_model_or_effort("1", true, "fable").is_ok());
    CHECK(r.mgr->start_driver("1").is_ok());
    const auto& argv = r.host.spawned_specs().back().argv;
    std::string given;
    for (std::size_t i = 0; i + 1 < argv.size(); ++i) {
        if (argv[i] == "--model") given = argv[i + 1];
    }
    CHECK(given == "claude-fable-5-2[1m]");
    CHECK(r.mgr->session("1")->config.model == "fable");
    CHECK(r.mgr->set_model_or_effort("1", true, "haiku").is_ok());
    CHECK(r.mgr->submit_prompt("1", "go", nullptr, false, ++r.now).is_ok());
    r.say(R"({"type":"result","subtype":"success","is_error":false,"result":"done"})");
    CHECK(r.mgr->set_model_or_effort("1", true, "fable").is_ok());
    CHECK(r.mgr->submit_prompt("1", "on", nullptr, false, ++r.now).is_ok());
    std::string changes;
    for (const auto& l : r.lines) {
        JsonValue doc;
        if (!parse_json(l, doc).is_ok()) continue;
        const JsonValue* q = doc.get("request");
        if (q && q->get_str("subtype") == "set_model") changes += q->get_str("model").value_or("-") + ";";
    }
    CHECK(changes == "haiku;claude-fable-5-2[1m];");
}

// With no model chosen a session runs on the first offered: from its next turn where the driver started before any was
// known, and from the start of every driver after. What another session of the account learns changes nothing under it.
void test_none_chosen_is_the_first() {
    Rig r(Harness::Claude);
    const auto told = [&] {
        std::string all;
        for (const auto& l : r.lines) {
            JsonValue doc;
            const JsonValue* q = parse_json(l, doc).is_ok() ? doc.get("request") : nullptr;
            if (q && q->get_str("subtype") == "set_model") all += q->get_str("model").value_or("-") + ";";
        }
        return all;
    };
    const auto turn = [&] {
        CHECK(r.mgr->submit_prompt("1", "go", nullptr, false, ++r.now).is_ok());
        r.say(R"({"type":"result","subtype":"success","is_error":false,"result":"done"})");
    };
    turn();
    CHECK(told().empty());
    r.say(claude_models(kFable));
    CHECK(told().empty());
    turn();
    turn();
    CHECK(told() == "claude-fable-5-2;");
    CHECK(r.mgr->session("1")->config.model.empty() && r.mgr->session("1")->transcript.back().text != "claude-fable-5-2");
    CHECK(r.mgr->handle_driver_crash("1", "ended").is_ok());
    CHECK(r.mgr->start_driver("1").is_ok());
    const auto& argv = r.host.spawned_specs().back().argv;
    bool given = false;
    for (std::size_t i = 0; i + 1 < argv.size(); ++i) given = given || (argv[i] == "--model" && argv[i + 1] == "claude-fable-5-2");
    CHECK(given);
    // Another session's driver, of a newer Claude, names another model first.
    r.add("2", Harness::Claude, "main");
    r.host.set_reply_handler([&r](std::string_view line) -> std::vector<std::string> {
        r.lines.emplace_back(line);
        if (line.find("\"initialize\"") == std::string_view::npos) return {};
        return {claude_models(R"({"value":"saga","resolvedModel":"claude-saga-6"})")};
    });
    CHECK(r.mgr->start_driver("2").is_ok());
    CHECK(r.mgr->poll_session("2", 0, ++r.now).is_ok());
    CHECK(r.known(Harness::Claude) == "saga>claude-saga-6[]");
    turn();
    CHECK(told() == "claude-fable-5-2;");
}

void test_codex() {
    Rig r(Harness::Codex);
    r.say("{\"id\":" + r.id_of("initialize") + ",\"result\":{}}");
    r.say("{\"id\":" + r.id_of("account/read") + R"(,"result":{"account":{"type":"chatgpt","planType":"plus"}}})");
    r.say("{\"id\":" + r.id_of("thread/start") + ",\"result\":{\"thread\":{\"id\":\"t\"}}}");
    CHECK(r.id_of("model/list") != "none");
    const auto turn = [&] { return r.mgr->session("1")->open_turn; };
    CHECK(r.mgr->submit_prompt("1", "go", nullptr, false, ++r.now).is_ok());
    CHECK(turn() == 1);
    const auto answer = [&](const std::string& result) { r.say("{\"id\":" + r.id_of("model/list") + "," + result + "}"); };
    // Two pages; a hidden model is not offered.
    answer(R"("result":{"data":[{"id":"gpt-5.3","model":"gpt-5.3-2026","defaultReasoningEffort":"high","isDefault":true,)"
           R"("supportedReasoningEfforts":[{"reasoningEffort":"medium"},{"reasoningEffort":"high"}]},{"id":"old","hidden":true}],"nextCursor":"p2"})");
    CHECK(r.known(Harness::Codex) == "none");
    CHECK(r.lines.back().find("\"cursor\":\"p2\"") != std::string::npos);
    // The list moved between the pages: the first model comes again.
    answer(R"("result":{"data":[{"id":"gpt-5.3","model":"gpt-5.3-2026","defaultReasoningEffort":"high","supportedReasoningEfforts":)"
           R"([{"reasoningEffort":"medium"},{"reasoningEffort":"high"}]},{"id":"gpt-5.3-mini"}],"nextCursor":null})");
    CHECK(r.known(Harness::Codex) == "gpt-5.3>gpt-5.3-2026!high[medium,high] gpt-5.3-mini[]");
    // A harness that has no such question: no error of the turn that runs, and what was known stays.
    CHECK(r.mgr->handle_driver_crash("1", "ended").is_ok());
    CHECK(r.mgr->start_driver("1").is_ok());
    r.say("{\"id\":" + r.id_of("initialize") + ",\"result\":{}}");
    r.say("{\"id\":" + r.id_of("account/read") + R"(,"result":{"account":{"type":"chatgpt","planType":"plus"}}})");
    r.say("{\"id\":" + r.id_of("thread/resume") + ",\"result\":{\"thread\":{\"id\":\"t\"}}}");
    CHECK(r.mgr->submit_prompt("1", "again", nullptr, false, ++r.now).is_ok());
    const auto open = turn();
    CHECK(open != 0);
    answer(R"("error":{"code":-32601,"message":"unknown method"})");
    CHECK(turn() == open && !r.mgr->session("1")->last_turn_errored);
    CHECK(r.lines.back().find("\"model\":\"gpt-5.3\"") != std::string::npos);     // none chosen: the first
    CHECK(r.known(Harness::Codex) == "gpt-5.3>gpt-5.3-2026!high[medium,high] gpt-5.3-mini[]");
}

void test_a_list_that_goes_round() {
    Rig r(Harness::Codex);
    r.say("{\"id\":" + r.id_of("initialize") + ",\"result\":{}}");
    r.say("{\"id\":" + r.id_of("thread/start") + ",\"result\":{\"thread\":{\"id\":\"t\"}}}");
    for (int i = 0; i < 2; ++i) {
        r.say("{\"id\":" + r.id_of("model/list") + R"(,"result":{"data":[{"id":"m"}],"nextCursor":"same"}})");
    }
    const auto asked = r.lines.size();
    r.say("{\"id\":" + r.id_of("model/list") + R"(,"result":{"data":[{"id":"m"}],"nextCursor":"same"}})");
    CHECK(r.lines.size() == asked && r.known(Harness::Codex) == "none");
}

void test_antigravity() {
    Rig r(Harness::Antigravity, "");
    const auto opened = [&](const std::string& model, const std::string& levels, const std::string& level) {
        r.say(R"({"jsonrpc":"2.0","id":2,"result":{"sessionId":"s","configOptions":[{"id":"model","category":"model","currentValue":")" +
              model + R"(","options":[{"value":"neon"},{"value":"carbon"}]},{"id":"effort","category":"thought_level","currentValue":")" +
              level + R"(","options":[)" + levels + "]}]}}");
    };
    opened("neon", R"({"value":"low"},{"value":"high"})", "high");
    CHECK(r.known(Harness::Antigravity, "") == "neon!high[low,high] carbon[]");
    // Another model's levels are told when it runs, and the first's are kept.
    opened("carbon", R"({"value":"max"})", "max");
    CHECK(r.known(Harness::Antigravity, "") == "neon!high[low,high] carbon!max[max]");
    r.open();
    CHECK(r.known(Harness::Antigravity, "") == "neon!high[low,high] carbon!max[max]");
}

// Muse is asked as Codex is, in one page; and a running Grok model that has no levels any more keeps none.
void test_muse_and_grok() {
    Rig m(Harness::Muse);
    m.say("{\"id\":" + m.id_of("initialize") + ",\"result\":{}}");     // it is asked once it runs, as v1 asks
    m.say("{\"id\":" + m.id_of("model/list") + R"(,"result":{"models":[{"modelId":"muse-spark","defaultReasoningEffort":"high",)"
          R"("variants":["low","high"]},{"modelId":"muse-wonder"}]}})");
    CHECK(m.known(Harness::Muse) == "muse-spark!high[low,high] muse-wonder[]");
    Rig g(Harness::Grok);
    const auto opened = [&](const std::string& effort) {
        g.say(R"({"jsonrpc":"2.0","id":2,"result":{"sessionId":"s","configOptions":[{"id":"model","category":"model","currentValue":"grok-4",)"
              R"("options":[{"value":"grok-4"}]})" + effort + "]}}");
    };
    opened(R"(,{"id":"effort","category":"thought_level","currentValue":"high","options":[{"value":"low"},{"value":"high"}]})");
    CHECK(g.known(Harness::Grok) == "grok-4!high[low,high]");
    opened("");
    CHECK(g.known(Harness::Grok) == "grok-4[]");
}

// Grok's levels are worker types from the next start on, for its children at any effort (v1 grok_account.py _prepare and
// child_line); before its account has said any, only nexus-worker, at medium.
void test_grok_workers_at_every_effort() {
    Rig g(Harness::Grok);
    const auto workers = [&] {
        std::string out;
        for (const char* effort : {"high", "low", "medium", "xhigh"}) {
            const auto file = std::filesystem::path(g.home) / ".grok/agents" / ("nexus-worker-" + std::string(effort) + ".md");
            if (std::filesystem::exists(file)) out += (out.empty() ? "" : " ") + std::string(effort);
        }
        return out;
    };
    CHECK(workers().empty());
    const auto opened = [&](const std::string& levels) {
        g.say(R"({"jsonrpc":"2.0","id":2,"result":{"sessionId":"s","configOptions":[{"id":"model","category":"model","currentValue":"grok-4",)"
              R"("options":[{"value":"grok-4"}]},{"id":"effort","category":"thought_level","currentValue":"high","options":[)" + levels + "]}]}}");
    };
    opened(R"({"value":"low"},{"value":"medium"},{"value":"high"})");
    CHECK(g.known(Harness::Grok) == "grok-4!high[low,medium,high]");
    g.open();   // the next server, whose store has the account's levels
    g.add("2", Harness::Grok, "main");
    g.lines.clear();
    CHECK(g.mgr->start_driver("2").is_ok());
    CHECK(workers() == "high low medium");
}

void test_too_large_is_not_kept() {
    Rig r(Harness::Claude);
    std::string rows;
    for (int i = 0; i < 400; ++i) rows += (i ? "," : "") + (R"({"value":"model-with-a-long-name-)" + std::to_string(i) + "\"}");
    r.say(claude_models(rows));
    CHECK(r.mgr->catalogs_version() == 0);
    std::optional<HarnessCatalog> stored;
    CHECK(ModelCatalogStore::load(*r.store, Harness::Claude, stored, "main").is_ok() && !stored);
}

} // namespace

int main() {
    test_claude();
    test_none_chosen_is_the_first();
    test_codex();
    test_a_list_that_goes_round();
    test_antigravity();
    test_muse_and_grok();
    test_grok_workers_at_every_effort();
    test_too_large_is_not_kept();
    std::printf("app_drivers_model_catalog_test: %d checks, %d failed\n", g_checks, g_failed);
    return g_failed == 0 ? 0 : 1;
}

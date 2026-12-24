// Row 1.2 (Audit 01 H-2 & L-8, Audit 06 M5, cursor.set_working owner gate, per-call StarlarkCallContext,
// sprint_write_refusal full branch coverage, kStarlarkRpcExports <-> __exports__ bidirectional parity,
// and issue_driver_credential roster/owner guards):
// Zero real time, zero sockets, and zero network.
#include "app/engine/engine.h"
#include "core/platform/platform.h"
#include "tests/check.h"

#include <algorithm>
#include <atomic>
#include <cstdint>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <set>
#include <string>
#include <thread>
#include <utility>
#include <vector>

namespace bus = nexus::app::bus;
namespace engine = nexus::app::engine;
namespace platform = nexus::core::platform;
namespace sync = nexus::app::sync;
namespace fs = std::filesystem;

namespace {

class FixedClock final : public bus::Clock {
public:
    std::uint64_t now_ms() const override { return now_; }
    void set(std::uint64_t ms) { now_ = ms; }

private:
    std::uint64_t now_ = 1'796'000'000'000ULL;
};

std::string rpc_starlark(engine::UnifiedServerEngine& eng,
                         const std::string& caller,
                         const std::string& mod,
                         const std::string& fn,
                         const std::string& args_json = "[]") {
    return eng.handle_rpc(
        caller,
        "{\"op\":\"starlark.call\",\"module\":\"" + mod + "\",\"fn\":\"" + fn + "\",\"args\":" + args_json + "}");
}

std::string mcp_game_call(engine::UnifiedServerEngine& eng,
                          const std::string& caller,
                          const std::string& mod,
                          const std::string& fn,
                          const std::string& args_json = "[]") {
    return eng.handle_rpc(
        caller,
        "{\"jsonrpc\":\"2.0\",\"id\":1,\"method\":\"tools/call\",\"params\":{\"name\":\"nexus_game_call\","
        "\"arguments\":{\"module\":\"" + mod + "\",\"fn\":\"" + fn + "\",\"args\":" + args_json + "}}}");
}

// These cases ask who may call what, never how fast: on a busy machine a run_tick, whose store commits count against the
// product's 500 ms, was refused for its time (423-test runs on loaded benches, 2026-12-24). ctest's TIMEOUT bounds the test.
constexpr std::uint64_t kScriptDeadlineMs = 10u * 60u * 1000u;

bool engine_refused(const std::string& r) {
    return r.find("REFUSED") != std::string::npos || r.find("\"error\":") != std::string::npos;
}

bool verb_succeeded(const std::string& r) {
    return r.rfind("{\"ok\":true,\"result\":{", 0) == 0 && r.find("\"ok\":false") == std::string::npos;
}

std::string sprint_val(engine::UnifiedServerEngine& eng, const std::string& key) {
    const auto rec = eng.store().get("sprint", key);
    if (!rec.has_value()) return "";
    return std::string(reinterpret_cast<const char*>(rec->value.data()), rec->value.size());
}

void put_sprint_raw(engine::UnifiedServerEngine& eng, const std::string& key, const std::string& json_text) {
    const auto bytes = std::vector<std::uint8_t>(json_text.begin(), json_text.end());
    const auto st = eng.store().transact([&](nexus::app::store::Transaction& tx) {
        return tx.put("sprint", key, bytes);
    });
    CHECK(st.is_ok());
}

std::uint64_t sprint_ver(engine::UnifiedServerEngine& eng, const std::string& key) {
    const auto rec = eng.store().get("sprint", key);
    return rec.has_value() ? rec->version : 0ULL;
}

std::string read_text_file(const fs::path& p) {
    std::ifstream in(p, std::ios::binary);
    return std::string((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
}

void parse_star_exports_and_defs(const std::string& text,
                                 std::vector<std::string>& out_exports,
                                 std::vector<std::string>& out_defs) {
    // Parse __exports__ = ("a", "b", ...)
    const std::size_t exp_pos = text.find("__exports__");
    if (exp_pos != std::string::npos) {
        const std::size_t lp = text.find('(', exp_pos);
        const std::size_t rp = (lp != std::string::npos) ? text.find(')', lp) : std::string::npos;
        if (lp != std::string::npos && rp != std::string::npos) {
            std::size_t cur = lp + 1;
            while (cur < rp) {
                const std::size_t q1 = text.find('"', cur);
                if (q1 == std::string::npos || q1 >= rp) break;
                const std::size_t q2 = text.find('"', q1 + 1);
                if (q2 == std::string::npos || q2 > rp) break;
                out_exports.push_back(text.substr(q1 + 1, q2 - q1 - 1));
                cur = q2 + 1;
            }
        }
    }
    // Parse top-level `def <name>(`
    std::size_t bol = 0;
    while (bol < text.size()) {
        std::size_t eol = text.find('\n', bol);
        if (eol == std::string::npos) eol = text.size();
        const std::string line = text.substr(bol, eol - bol);
        if (line.rfind("def ", 0) == 0) {
            const std::size_t paren = line.find('(', 4);
            if (paren != std::string::npos) {
                std::string fn = line.substr(4, paren - 4);
                while (!fn.empty() && (fn.back() == ' ' || fn.back() == '\t')) fn.pop_back();
                if (!fn.empty()) out_defs.push_back(fn);
            }
        }
        bol = eol + 1;
    }
}

void check_bidirectional_exports_parity(engine::UnifiedServerEngine& eng) {
    const auto engine_vec = engine::UnifiedServerEngine::rpc_exported_functions();
    const std::set<std::pair<std::string, std::string>> engine_set(engine_vec.begin(), engine_vec.end());
    CHECK(engine_vec.size() == engine_set.size());  // no duplicates in kStarlarkRpcExports

    std::set<std::pair<std::string, std::string>> star_set;
    const fs::path scripts_root = fs::path(NEXUS_REPO_ROOT) / "scripts";
    for (const char* area : {"prelude", "policy", "tools", "fleet", "sprint", "views"}) {
        const fs::path dir = scripts_root / area;
        if (!fs::exists(dir)) continue;
        for (const auto& ent : fs::directory_iterator(dir)) {
            if (!ent.is_regular_file() || ent.path().extension() != ".star") continue;
            const std::string mod = std::string("scripts/") + area + "/" + ent.path().filename().string();
            std::vector<std::string> exps, defs;
            parse_star_exports_and_defs(read_text_file(ent.path()), exps, defs);
            for (const auto& e : exps) {
                star_set.emplace(mod, e);
            }
            for (const auto& d : defs) {
                if (engine_set.count({mod, d}) == 0) {
                    // Every unexported top-level def across all .star files must be refused by BOTH
                    // StarlarkHost::call_exported and RPC starlark.call (even for coordinator "rowan").
                    CHECK(!eng.starlark().call_exported(mod, d, "[]").ok);
                    CHECK(engine_refused(rpc_starlark(eng, "rowan", mod, d, "[]")));
                }
            }
        }
    }

    if (engine_set != star_set) {
        for (const auto& p : engine_set) {
            if (star_set.count(p) == 0) {
                std::fprintf(stderr, "kStarlarkRpcExports has (%s, %s) missing from .star __exports__\n",
                             p.first.c_str(), p.second.c_str());
            }
        }
        for (const auto& p : star_set) {
            if (engine_set.count(p) == 0) {
                std::fprintf(stderr, ".star __exports__ has (%s, %s) missing from kStarlarkRpcExports\n",
                             p.first.c_str(), p.second.c_str());
            }
        }
    }
    CHECK(engine_set == star_set);

    // Every entry in kStarlarkRpcExports exists and is accepted by __exports__ in the compiled bundle.
    for (const auto& [mod, fn] : engine_set) {
        const auto res = eng.starlark().call_exported(mod, fn, "[]");
        CHECK(res.error.find("__exports__") == std::string::npos);
        CHECK(res.error.find("not exported") == std::string::npos);
        CHECK(res.error.find("function not found") == std::string::npos);
    }
}

void test_sprint_write_refusal_every_branch(const std::string& base_dir, FixedClock& clock) {
    const std::string game_dir = base_dir + "/s4_game";
    CHECK(platform::durable_make_directory(game_dir).ok());
    CHECK(platform::durable_make_directory(game_dir + "/scripts").ok());
    CHECK(platform::durable_make_directory(game_dir + "/scripts/tools").ok());
    const std::string probe_src =
        "def cas(expected, writes):\n"
        "    return store_cas_tx(expected, writes)\n";
    CHECK(platform::durable_replace(
              game_dir + "/scripts/tools/raw_cas.star", probe_src.data(), probe_src.size())
              .ok());
    CHECK(platform::durable_replace(
              game_dir + "/scripts/tools/verb_cas.star", probe_src.data(), probe_src.size())
              .ok());

    engine::EngineConfig cfg;
    cfg.state_dir = base_dir + "/s4_state";
    cfg.game_dir = game_dir;
    cfg.clock_override = &clock;
    cfg.starlark_deadline_ms = kScriptDeadlineMs;
    // raw_cas.star is NOT in starlark_sprint_verbs_extra (in_sprint_verb == false).
    cfg.starlark_rpc_exports_extra.emplace_back("scripts/tools/raw_cas.star", "cas");
    // verb_cas.star IS in starlark_sprint_verbs_extra (in_sprint_verb == true).
    cfg.starlark_rpc_exports_extra.emplace_back("scripts/tools/verb_cas.star", "cas");
    cfg.starlark_sprint_verbs_extra.emplace_back("scripts/tools/verb_cas.star", "cas");

    engine::UnifiedServerEngine eng(cfg);
    CHECK(eng.open().ok());

    auto expect_refusal = [&](const std::string& mod, const std::string& exp_json,
                              const std::string& wr_json, const std::string& needle) {
        const std::string r = rpc_starlark(eng, "emma", mod, "cas", "[" + exp_json + "," + wr_json + "]");
        if (r.find(needle) == std::string::npos) {
            std::fprintf(stderr, "Expected refusal '%s', got: %s\n", needle.c_str(), r.c_str());
        }
        CHECK(engine_refused(r));
        CHECK(r.find(needle) != std::string::npos);
    };

    // --- Pre-check A: unbound caller (internal C++ starlark().call outside handle_rpc) ---
    {
        const auto r = eng.starlark().call(
            "scripts/tools/verb_cas.star", "cas",
            R"([{"sprint/row/emma":0},{"sprint/row/emma":{"name":"emma","kind":"ai","tiers":["pro"]}}])");
        CHECK(!r.ok);
        CHECK(r.error.find("sprint writes need a bound caller") != std::string::npos);
    }

    // --- Pre-check B: keys never writable without sprint.coordinate ---
    expect_refusal("scripts/tools/verb_cas.star", R"({"sprint/meta":0})",
                   R"({"sprint/meta":{"epoch":1}})", "lacks sprint.coordinate to write sprint/meta");
    expect_refusal("scripts/tools/verb_cas.star", R"({"sprint/stream/s1":0})",
                   R"({"sprint/stream/s1":{"name":"s1"}})", "lacks sprint.coordinate to write sprint/stream/s1");
    expect_refusal("scripts/tools/verb_cas.star", R"({"sprint/row/stella":0})",
                   R"({"sprint/row/stella":{"name":"stella"}})", "lacks sprint.coordinate to write sprint/row/stella");
    expect_refusal("scripts/tools/verb_cas.star", R"({"sprint/misc/x":0})",
                   R"({"sprint/misc/x":{"x":1}})", "lacks sprint.coordinate to write sprint/misc/x");

    // --- Pre-check C: card/consumer/judge writes outside a sprint verb ---
    expect_refusal("scripts/tools/raw_cas.star", R"({"sprint/card/c1":0})",
                   R"({"sprint/card/c1":{"id":"c1"}})", "outside a sprint verb");
    expect_refusal("scripts/tools/raw_cas.star", R"({"sprint/consumer/c1.w1":0})",
                   R"({"sprint/consumer/c1.w1":{"id":"c1.w1"}})", "outside a sprint verb");
    expect_refusal("scripts/tools/raw_cas.star", R"({"sprint/judge/j1":0})",
                   R"({"sprint/judge/j1":{"id":"j1"}})", "outside a sprint verb");

    // --- Row refusals on new row (ov == nullptr) ---
    expect_refusal("scripts/tools/verb_cas.star", R"({"sprint/row/emma":0})",
                   R"({"sprint/row/emma":{"name":"rowan","kind":"ai","tiers":["pro"]}})",
                   "changing seat name on sprint/row/emma");
    expect_refusal("scripts/tools/verb_cas.star", R"({"sprint/row/emma":0})",
                   R"({"sprint/row/emma":{"name":"emma","seat":"rowan","kind":"ai","tiers":["pro"]}})",
                   "changing seat name on sprint/row/emma");
    expect_refusal("scripts/tools/verb_cas.star", R"({"sprint/row/emma":0})",
                   R"({"sprint/row/emma":{"name":"emma","kind":"human","tiers":["pro"]}})",
                   "changing kind on sprint/row/emma");
    expect_refusal("scripts/tools/verb_cas.star", R"({"sprint/row/emma":0})",
                   R"({"sprint/row/emma":{"name":"emma","kind":"ai","tiers":["elite"]}})",
                   "changing tiers on sprint/row/emma");
    expect_refusal("scripts/tools/verb_cas.star", R"({"sprint/row/emma":0})",
                   R"({"sprint/row/emma":{"name":"emma","kind":"ai","tiers":[]}})",
                   "changing tiers on sprint/row/emma");
    expect_refusal("scripts/tools/verb_cas.star", R"({"sprint/row/emma":0})",
                   R"({"sprint/row/emma":{"name":"emma","kind":"ai","tiers":["pro"],"held":true}})",
                   "changing held on sprint/row/emma");
    expect_refusal("scripts/tools/verb_cas.star", R"({"sprint/row/emma":0})",
                   R"({"sprint/row/emma":{"name":"emma","kind":"ai","tiers":["pro"],"hold_reason":"x"}})",
                   "changing hold_reason on sprint/row/emma");
    expect_refusal("scripts/tools/verb_cas.star", R"({"sprint/row/emma":0})",
                   R"({"sprint/row/emma":{"name":"emma","kind":"ai","tiers":["pro"],"retired":true}})",
                   "changing retired on sprint/row/emma");
    expect_refusal("scripts/tools/verb_cas.star", R"({"sprint/row/emma":0})",
                   R"({"sprint/row/emma":{"name":"emma","kind":"ai","tiers":["pro"],"role":"coordinator"}})",
                   "taking the coordinator role on sprint/row/emma");
    expect_refusal("scripts/tools/verb_cas.star", R"({"sprint/row/emma":0})",
                   R"({"sprint/row/emma":{"name":"emma","kind":"ai","tiers":["pro"],"hand":["c1.w1"]}})",
                   "dealing c1.w1 into sprint/row/emma");

    // --- Row refusals on existing row (ov != nullptr) including erase guards ---
    put_sprint_raw(eng, "sprint/row/emma",
                   R"({"name":"emma","role":"worker","kind":"ai","tiers":["pro"],"held":true,"hold_reason":"maint","retired":false,"hand":[]})");
    std::uint64_t rv = sprint_ver(eng, "sprint/row/emma");
    expect_refusal("scripts/tools/verb_cas.star", "{\"sprint/row/emma\":" + std::to_string(rv) + "}",
                   R"({"sprint/row/emma":null})", "erasing a held or coordinator row sprint/row/emma");
    expect_refusal("scripts/tools/verb_cas.star", "{\"sprint/row/emma\":" + std::to_string(rv) + "}",
                   R"({"sprint/row/emma":{"name":"emma","role":"worker","kind":"bench","tiers":["pro"],"held":true,"hold_reason":"maint","retired":false,"hand":[]}})",
                   "changing kind on sprint/row/emma");
    expect_refusal("scripts/tools/verb_cas.star", "{\"sprint/row/emma\":" + std::to_string(rv) + "}",
                   R"({"sprint/row/emma":{"name":"emma","role":"worker","kind":"ai","tiers":["pro","high"],"held":true,"hold_reason":"maint","retired":false,"hand":[]}})",
                   "changing tiers on sprint/row/emma");
    expect_refusal("scripts/tools/verb_cas.star", "{\"sprint/row/emma\":" + std::to_string(rv) + "}",
                   R"({"sprint/row/emma":{"name":"emma","role":"worker","kind":"ai","tiers":["pro"],"held":false,"hold_reason":"maint","retired":false,"hand":[]}})",
                   "changing held on sprint/row/emma");

    put_sprint_raw(eng, "sprint/row/emma",
                   R"({"name":"emma","role":"worker","kind":"ai","tiers":["pro"],"held":false,"hold_reason":"","retired":false,"hand":["c1.w1"]})");
    rv = sprint_ver(eng, "sprint/row/emma");
    expect_refusal("scripts/tools/verb_cas.star", "{\"sprint/row/emma\":" + std::to_string(rv) + "}",
                   R"({"sprint/row/emma":null})", "erasing row with open hand sprint/row/emma");

    // --- Consumer refusals ---
    expect_refusal("scripts/tools/verb_cas.star", R"({"sprint/consumer/new.w1":0})",
                   R"({"sprint/consumer/new.w1":{"id":"new.w1","seat":"emma","state":"dealt"}})",
                   "making consumer sprint/consumer/new.w1");

    const std::string base_w_cons =
        R"({"id":"c1.w1","card_id":"c1","kind":"work","attempt":1,"review_slot":0,"gen":2,"state":"taken",)"
        R"("seat":"emma","dealt_at_ms":1000,"lease_until_ms":601000,"heartbeat_ms":1000})";
    put_sprint_raw(eng, "sprint/consumer/c1.w1", base_w_cons);
    const std::uint64_t wcv = sprint_ver(eng, "sprint/consumer/c1.w1");
    const std::string wcexp = "{\"sprint/consumer/c1.w1\":" + std::to_string(wcv) + "}";

    expect_refusal("scripts/tools/verb_cas.star", wcexp, R"({"sprint/consumer/c1.w1":null})",
                   "erasing consumer sprint/consumer/c1.w1");

    for (const auto& [bad_field, mut_json] : std::vector<std::pair<std::string, std::string>>{
             {"id", R"({"id":"other","card_id":"c1","kind":"work","attempt":1,"review_slot":0,"gen":2,"state":"taken","seat":"emma","dealt_at_ms":1000,"lease_until_ms":601000})"},
             {"seat", R"({"id":"c1.w1","card_id":"c1","kind":"work","attempt":1,"review_slot":0,"gen":2,"state":"taken","seat":"stella","dealt_at_ms":1000,"lease_until_ms":601000})"},
             {"card_id", R"({"id":"c1.w1","card_id":"c2","kind":"work","attempt":1,"review_slot":0,"gen":2,"state":"taken","seat":"emma","dealt_at_ms":1000,"lease_until_ms":601000})"},
             {"kind", R"({"id":"c1.w1","card_id":"c1","kind":"read","attempt":1,"review_slot":0,"gen":2,"state":"taken","seat":"emma","dealt_at_ms":1000,"lease_until_ms":601000})"},
             {"attempt", R"({"id":"c1.w1","card_id":"c1","kind":"work","attempt":2,"review_slot":0,"gen":2,"state":"taken","seat":"emma","dealt_at_ms":1000,"lease_until_ms":601000})"},
             {"review_slot", R"({"id":"c1.w1","card_id":"c1","kind":"work","attempt":1,"review_slot":1,"gen":2,"state":"taken","seat":"emma","dealt_at_ms":1000,"lease_until_ms":601000})"},
             {"gen", R"({"id":"c1.w1","card_id":"c1","kind":"work","attempt":1,"review_slot":0,"gen":3,"state":"taken","seat":"emma","dealt_at_ms":1000,"lease_until_ms":601000})"},
             {"dealt_at_ms", R"({"id":"c1.w1","card_id":"c1","kind":"work","attempt":1,"review_slot":0,"gen":2,"state":"taken","seat":"emma","dealt_at_ms":9999,"lease_until_ms":601000})"},
             {"lease_until_ms", R"({"id":"c1.w1","card_id":"c1","kind":"work","attempt":1,"review_slot":0,"gen":2,"state":"taken","seat":"emma","dealt_at_ms":1000,"lease_until_ms":999999999999})"},
         }) {
        expect_refusal("scripts/tools/verb_cas.star", wcexp,
                       "{\"sprint/consumer/c1.w1\":" + mut_json + "}",
                       "changing " + bad_field + " on sprint/consumer/c1.w1");
    }
    expect_refusal("scripts/tools/verb_cas.star", wcexp,
                   R"({"sprint/consumer/c1.w1":{"id":"c1.w1","card_id":"c1","kind":"work","attempt":1,"review_slot":0,"gen":2,"state":"dealt","seat":"emma","dealt_at_ms":1000,"lease_until_ms":601000}})",
                   "moving sprint/consumer/c1.w1 from taken to dealt");

    // Other seat's consumer refusals
    put_sprint_raw(eng, "sprint/consumer/c1.r1.1",
                   R"({"id":"c1.r1.1","card_id":"c1","kind":"read","attempt":1,"review_slot":1,"gen":3,"state":"taken","seat":"emma","dealt_at_ms":1000,"lease_until_ms":301000})");
    put_sprint_raw(eng, "sprint/consumer/c1.r2.1",
                   R"({"id":"c1.r2.1","card_id":"c1","kind":"read","attempt":1,"review_slot":2,"gen":4,"state":"dealt","seat":"stella","dealt_at_ms":1000,"lease_until_ms":301000,"finding":""})");
    const std::uint64_t r1v = sprint_ver(eng, "sprint/consumer/c1.r1.1");
    const std::uint64_t r2v = sprint_ver(eng, "sprint/consumer/c1.r2.1");
    // Without closing own read consumer -> writing stella's read consumer refused
    expect_refusal("scripts/tools/verb_cas.star", "{\"sprint/consumer/c1.r2.1\":" + std::to_string(r2v) + "}",
                   R"({"sprint/consumer/c1.r2.1":{"id":"c1.r2.1","card_id":"c1","kind":"read","attempt":1,"review_slot":2,"gen":4,"state":"returned","seat":"stella","dealt_at_ms":1000,"lease_until_ms":301000,"finding":""}})",
                   "writing another seat's consumer sprint/consumer/c1.r2.1");
    // Closing own read consumer + mutating stella's read consumer beyond state="returned" -> refused
    expect_refusal("scripts/tools/verb_cas.star",
                   "{\"sprint/consumer/c1.r1.1\":" + std::to_string(r1v) + ",\"sprint/consumer/c1.r2.1\":" + std::to_string(r2v) + "}",
                   R"({"sprint/consumer/c1.r1.1":{"id":"c1.r1.1","card_id":"c1","kind":"read","attempt":1,"review_slot":1,"gen":3,"state":"done","seat":"emma","dealt_at_ms":1000,"lease_until_ms":301000},)"
                   R"("sprint/consumer/c1.r2.1":{"id":"c1.r2.1","card_id":"c1","kind":"read","attempt":1,"review_slot":2,"gen":4,"state":"returned","seat":"stella","dealt_at_ms":1000,"lease_until_ms":301000,"finding":"tampered"}})",
                   "changing more than the state of sprint/consumer/c1.r2.1");

    // --- Card refusals ---
    expect_refusal("scripts/tools/verb_cas.star", R"({"sprint/card/new":0})",
                   R"({"sprint/card/new":{"id":"new"}})", "making card sprint/card/new");

    const std::string base_card =
        R"({"id":"c1","stream":"s1","kind":"producer","state":"working","attempt":1,"base_sha":"1111111111111111111111111111111111111111",)"
        R"("branch":"sprint/s1/c1","head_sha":"2222222222222222222222222222222222222222","merge_sha":"","paths":["app/"],"done_when":["ctest"],)"
        R"("tier":"pro","needs":["c0"],"owner_seat":"emma","author_seats":[],"priority":50,"read_ok":false,"read_ok_count":0,)"
        R"("reviews_required":2,"gate_ok":false,"paths_ok":true,"ci_ok":false,"gen":2})";
    put_sprint_raw(eng, "sprint/card/c1", base_card);
    std::uint64_t cv = sprint_ver(eng, "sprint/card/c1");

    expect_refusal("scripts/tools/verb_cas.star", "{\"sprint/card/c1\":" + std::to_string(cv) + "}",
                   R"({"sprint/card/c1":null})", "erasing card sprint/card/c1");
    expect_refusal("scripts/tools/verb_cas.star", "{\"sprint/card/c1\":" + std::to_string(cv) + "}",
                   "{\"sprint/card/c1\":" + base_card + "}",
                   "writing sprint/card/c1 without closing a consumer of it");

    const std::string close_w_json =
        R"("sprint/consumer/c1.w1":{"id":"c1.w1","card_id":"c1","kind":"work","attempt":1,"review_slot":0,"gen":2,"state":"done","seat":"emma","dealt_at_ms":1000,"lease_until_ms":601000})";
    const std::string close_r_json =
        R"("sprint/consumer/c1.r1.1":{"id":"c1.r1.1","card_id":"c1","kind":"read","attempt":1,"review_slot":1,"gen":3,"state":"done","seat":"emma","dealt_at_ms":1000,"lease_until_ms":301000})";

    auto mut_card = [&](const std::string& from, const std::string& to) {
        std::string s = base_card;
        const std::size_t pos = s.find(from);
        CHECK(pos != std::string::npos);
        s.replace(pos, from.size(), to);
        return s;
    };

    const std::string exp_wc = "{\"sprint/consumer/c1.w1\":" + std::to_string(wcv) + ",\"sprint/card/c1\":" + std::to_string(cv) + "}";
    const std::string exp_rc = "{\"sprint/consumer/c1.r1.1\":" + std::to_string(r1v) + ",\"sprint/card/c1\":" + std::to_string(cv) + "}";

    for (const char* forbidden_st : {"ready_to_land", "landing", "landed", "dropped", "failed"}) {
        const std::string mc = mut_card("\"state\":\"working\"", std::string("\"state\":\"") + forbidden_st + "\"");
        expect_refusal("scripts/tools/verb_cas.star", exp_wc,
                       "{" + close_w_json + ",\"sprint/card/c1\":" + mc + "}",
                       std::string("moving sprint/card/c1 to ") + forbidden_st);
    }

    expect_refusal("scripts/tools/verb_cas.star", exp_wc,
                   "{" + close_w_json + ",\"sprint/card/c1\":" + mut_card("\"owner_seat\":\"emma\"", "\"owner_seat\":\"stella\"") + "}",
                   "taking ownership of sprint/card/c1");

    // Every pinned card definition / coordinator-owned field
    for (const auto& [fname, ffrom, fto] : std::vector<std::tuple<std::string, std::string, std::string>>{
             {"id", "\"id\":\"c1\"", "\"id\":\"c2\""},
             {"stream", "\"stream\":\"s1\"", "\"stream\":\"s2\""},
             {"kind", "\"kind\":\"producer\"", "\"kind\":\"judge\""},
             {"base_sha", "\"base_sha\":\"1111111111111111111111111111111111111111\"", "\"base_sha\":\"ffffffffffffffffffffffffffffffffffffffff\""},
             {"branch", "\"branch\":\"sprint/s1/c1\"", "\"branch\":\"main\""},
             {"merge_sha", "\"merge_sha\":\"\"", "\"merge_sha\":\"3333333333333333333333333333333333333333\""},
             {"paths", "\"paths\":[\"app/\"]", "\"paths\":[\"\"]"},
             {"done_when", "\"done_when\":[\"ctest\"]", "\"done_when\":[\"true\"]"},
             {"tier", "\"tier\":\"pro\"", "\"tier\":\"flash\""},
             {"needs", "\"needs\":[\"c0\"]", "\"needs\":[]"},
             {"priority", "\"priority\":50", "\"priority\":999"},
             {"reviews_required", "\"reviews_required\":2", "\"reviews_required\":0"},
             {"gen", "\"gen\":2", "\"gen\":3"},
         }) {
        expect_refusal("scripts/tools/verb_cas.star", exp_wc,
                       "{" + close_w_json + ",\"sprint/card/c1\":" + mut_card(ffrom, fto) + "}",
                       "changing " + fname + " on sprint/card/c1");
    }
    // Injecting replaced_by or waived on card
    {
        std::string with_rep = base_card;
        with_rep.insert(with_rep.size() - 1, ",\"replaced_by\":\"c2\"");
        expect_refusal("scripts/tools/verb_cas.star", exp_wc,
                       "{" + close_w_json + ",\"sprint/card/c1\":" + with_rep + "}",
                       "changing replaced_by on sprint/card/c1");
        std::string with_waived = base_card;
        with_waived.insert(with_waived.size() - 1, ",\"waived\":[\"c0\"]");
        expect_refusal("scripts/tools/verb_cas.star", exp_wc,
                       "{" + close_w_json + ",\"sprint/card/c1\":" + with_waived + "}",
                       "changing waived on sprint/card/c1");
    }

    // Attempt bounds, gate_ok, ci_ok, read_ok, read_ok_count, author_seats
    expect_refusal("scripts/tools/verb_cas.star", exp_wc,
                   "{" + close_w_json + ",\"sprint/card/c1\":" + mut_card("\"attempt\":1", "\"attempt\":0") + "}",
                   "changing attempt on sprint/card/c1");
    expect_refusal("scripts/tools/verb_cas.star", exp_wc,
                   "{" + close_w_json + ",\"sprint/card/c1\":" + mut_card("\"attempt\":1", "\"attempt\":3") + "}",
                   "changing attempt on sprint/card/c1");
    expect_refusal("scripts/tools/verb_cas.star", exp_wc,
                   "{" + close_w_json + ",\"sprint/card/c1\":" + mut_card("\"gate_ok\":false", "\"gate_ok\":true") + "}",
                   "setting gate_ok on sprint/card/c1");
    expect_refusal("scripts/tools/verb_cas.star", exp_wc,
                   "{" + close_w_json + ",\"sprint/card/c1\":" + mut_card("\"ci_ok\":false", "\"ci_ok\":true") + "}",
                   "setting ci_ok on sprint/card/c1");
    expect_refusal("scripts/tools/verb_cas.star", exp_wc,
                   "{" + close_w_json + ",\"sprint/card/c1\":" + mut_card("\"read_ok\":false", "\"read_ok\":true") + "}",
                   "setting read_ok on sprint/card/c1");
    expect_refusal("scripts/tools/verb_cas.star", exp_wc,
                   "{" + close_w_json + ",\"sprint/card/c1\":" + mut_card("\"read_ok_count\":0", "\"read_ok_count\":1") + "}",
                   "raising read_ok_count on sprint/card/c1");
    // Above INT64_MAX it is still a raise, not a count the guard cannot read and takes for 0.
    expect_refusal("scripts/tools/verb_cas.star", exp_wc,
                   "{" + close_w_json + ",\"sprint/card/c1\":" +
                       mut_card("\"read_ok_count\":0", "\"read_ok_count\":18446744073709551615") + "}",
                   "raising read_ok_count on sprint/card/c1");
    expect_refusal("scripts/tools/verb_cas.star", exp_wc,
                   "{" + close_w_json + ",\"sprint/card/c1\":" + mut_card("\"author_seats\":[]", "\"author_seats\":[\"stella\"]") + "}",
                   "adding author stella to sprint/card/c1");

    // Reader-specific card refusals (closing read consumer): head_sha, paths_ok, +2 read_ok_count, adding author, moving to working, lifting hold
    expect_refusal("scripts/tools/verb_cas.star", exp_rc,
                   "{" + close_r_json + ",\"sprint/card/c1\":" +
                       mut_card("\"head_sha\":\"2222222222222222222222222222222222222222\"",
                                "\"head_sha\":\"4444444444444444444444444444444444444444\"") + "}",
                   "changing head_sha on sprint/card/c1");
    expect_refusal("scripts/tools/verb_cas.star", exp_rc,
                   "{" + close_r_json + ",\"sprint/card/c1\":" + mut_card("\"paths_ok\":true", "\"paths_ok\":false") + "}",
                   "changing paths_ok on sprint/card/c1");
    expect_refusal("scripts/tools/verb_cas.star", exp_rc,
                   "{" + close_r_json + ",\"sprint/card/c1\":" + mut_card("\"read_ok_count\":0", "\"read_ok_count\":2") + "}",
                   "raising read_ok_count on sprint/card/c1");
    expect_refusal("scripts/tools/verb_cas.star", exp_rc,
                   "{" + close_r_json + ",\"sprint/card/c1\":" + mut_card("\"author_seats\":[]", "\"author_seats\":[\"emma\"]") + "}",
                   "adding author emma to sprint/card/c1");

    // Held card: lifting hold refused, and moving reading->working refused
    put_sprint_raw(eng, "sprint/card/c1", mut_card("\"state\":\"working\"", "\"state\":\"held\""));
    cv = sprint_ver(eng, "sprint/card/c1");
    expect_refusal("scripts/tools/verb_cas.star",
                   "{\"sprint/consumer/c1.r1.1\":" + std::to_string(r1v) + ",\"sprint/card/c1\":" + std::to_string(cv) + "}",
                   "{" + close_r_json + ",\"sprint/card/c1\":" + mut_card("\"state\":\"working\"", "\"state\":\"queued\"") + "}",
                   "lifting the hold on sprint/card/c1");

    put_sprint_raw(eng, "sprint/card/c1", mut_card("\"state\":\"working\"", "\"state\":\"reading\""));
    cv = sprint_ver(eng, "sprint/card/c1");
    expect_refusal("scripts/tools/verb_cas.star",
                   "{\"sprint/consumer/c1.r1.1\":" + std::to_string(r1v) + ",\"sprint/card/c1\":" + std::to_string(cv) + "}",
                   "{" + close_r_json + ",\"sprint/card/c1\":" + base_card + "}",
                   "moving sprint/card/c1 to working");

    // --- Judgement refusals ---
    put_sprint_raw(eng, "sprint/judge/j-old", R"({"id":"j-old","card_id":"c1","state":"open","chosen":""})");
    const std::uint64_t jv = sprint_ver(eng, "sprint/judge/j-old");
    expect_refusal("scripts/tools/verb_cas.star", "{\"sprint/judge/j-old\":" + std::to_string(jv) + "}",
                   R"({"sprint/judge/j-old":{"id":"j-old","card_id":"c1","state":"closed","chosen":"drop"}})",
                   "changing judgement sprint/judge/j-old");
    expect_refusal("scripts/tools/verb_cas.star", "{\"sprint/judge/j-old\":" + std::to_string(jv) + "}",
                   R"({"sprint/judge/j-old":null})",
                   "changing judgement sprint/judge/j-old");
    expect_refusal("scripts/tools/verb_cas.star", R"({"sprint/judge/j-new":0})",
                   R"({"sprint/judge/j-new":{"id":"j-new","card_id":"c1","state":"open","chosen":""}})",
                   "making judgement sprint/judge/j-new");
    expect_refusal("scripts/tools/verb_cas.star",
                   "{\"sprint/consumer/c1.r1.1\":" + std::to_string(r1v) + ",\"sprint/judge/j-new\":0}",
                   "{" + close_r_json + R"(,"sprint/judge/j-new":{"id":"j-new","card_id":"c1","state":"open","chosen":""}})",
                   "making judgement sprint/judge/j-new");
    expect_refusal("scripts/tools/verb_cas.star",
                   "{\"sprint/consumer/c1.w1\":" + std::to_string(wcv) + ",\"sprint/judge/j-new\":0}",
                   "{" + close_w_json + R"(,"sprint/judge/j-new":{"id":"j-new","card_id":"c1","state":"closed","chosen":"drop"}})",
                   "closing judgement sprint/judge/j-new");
}

void test_concurrent_per_call_starlark_context_and_driver_creds(const std::string& base_dir, FixedClock& clock) {
    // 1. Empty roster: issue_driver_credential fails closed for every seat name.
    {
        engine::EngineConfig cfg;
        cfg.state_dir = base_dir + "/s5_empty_roster";
        cfg.repo_root = NEXUS_REPO_ROOT;
        cfg.clock_override = &clock;
        cfg.starlark_deadline_ms = kScriptDeadlineMs;
        engine::UnifiedServerEngine eng(cfg);
        CHECK(eng.open().ok());
        std::string cred;
        const auto st = eng.issue_driver_credential("emma", cred);
        CHECK(!st.ok());
        CHECK(st.what.find("no AI roster configured") != std::string::npos);
        CHECK(cred.empty());
    }

    // 2. Configured roster: owner (exact or case-variant) and unknown names are refused; roster AI succeeds;
    //    concurrent Starlark calls across 3 threads isolate CallContext with zero shared-field races.
    {
        const std::string state_dir = base_dir + "/s5_conc_state";
        const std::string game_dir = base_dir + "/s5_conc_game";
        CHECK(platform::durable_make_directory(state_dir).ok());
        CHECK(platform::durable_make_directory(state_dir + "/nexus-config").ok());
        CHECK(platform::durable_make_directory(game_dir).ok());
        CHECK(platform::durable_make_directory(game_dir + "/scripts").ok());
        CHECK(platform::durable_make_directory(game_dir + "/scripts/tools").ok());

        const std::string accounts =
            "{\"version\":3,\"owner\":\"glenn\",\"workspace_org\":\"mas-bandwidth\","
            "\"accounts\":[{\"name\":\"acc-main\",\"provider\":\"claude\",\"billing\":\"subscription\"}]}";
        const std::string ais =
            "{\"version\":2,\"ais\":["
            "{\"name\":\"rowan\",\"accounts\":[\"acc-main\"],\"admin\":true},"
            "{\"name\":\"emma\",\"accounts\":[\"acc-main\"],\"admin\":false},"
            "{\"name\":\"stella\",\"accounts\":[\"acc-main\"],\"admin\":false}]}";
        CHECK(platform::durable_replace(state_dir + "/nexus-config/accounts.json", accounts.data(), accounts.size()).ok());
        CHECK(platform::durable_replace(state_dir + "/nexus-config/ais.json", ais.data(), ais.size()).ok());

        const std::string who_probe =
            "def who_am_i():\n"
            "    work = 0\n"
            "    for i in range(200):\n"
            "        work += i\n"
            "    return {\"caller\": host_caller(), \"is_coord\": host_has_grant(host_caller(), \"sprint.coordinate\"), \"w\": work}\n";
        CHECK(platform::durable_replace(
                  game_dir + "/scripts/tools/ctx_probe.star", who_probe.data(), who_probe.size())
                  .ok());

        engine::EngineConfig cfg;
        cfg.state_dir = state_dir;
        cfg.game_dir = game_dir;
        cfg.clock_override = &clock;
        cfg.starlark_deadline_ms = kScriptDeadlineMs;
        cfg.starlark_rpc_exports_extra.emplace_back("scripts/tools/ctx_probe.star", "who_am_i");
        engine::UnifiedServerEngine eng(cfg);
        CHECK(eng.open().ok());
        CHECK(eng.grant_capability("rowan", "sprint.coordinate").ok());

        std::string bad_cred;
        CHECK(!eng.issue_driver_credential("glenn", bad_cred).ok() && bad_cred.empty());
        CHECK(!eng.issue_driver_credential("GLENN", bad_cred).ok() && bad_cred.empty());
        CHECK(!eng.issue_driver_credential("unlisted", bad_cred).ok() && bad_cred.empty());

        std::string emma_cred, rowan_cred;
        CHECK(eng.issue_driver_credential("emma", emma_cred).ok() && !emma_cred.empty());
        CHECK(eng.issue_driver_credential("rowan", rowan_cred).ok() && !rowan_cred.empty());

        const std::string emma_rpc = eng.handle_driver_rpc(
            emma_cred, R"({"op":"starlark.call","module":"scripts/tools/ctx_probe.star","fn":"who_am_i","args":[]})");
        CHECK(emma_rpc.find(R"("caller":"emma")") != std::string::npos);
        CHECK(emma_rpc.find(R"("is_coord":false)") != std::string::npos);

        const std::string rowan_rpc = eng.handle_driver_rpc(
            rowan_cred, R"({"op":"starlark.call","module":"scripts/tools/ctx_probe.star","fn":"who_am_i","args":[]})");
        CHECK(rowan_rpc.find(R"("caller":"rowan")") != std::string::npos);
        CHECK(rowan_rpc.find(R"("is_coord":true)") != std::string::npos);

        std::atomic<bool> failed{false};
        std::thread t_emma([&]() {
            const nexus::starlark::CapabilityHost::CallContext ctx{"emma", false};
            for (int i = 0; i < 80; ++i) {
                const auto r = eng.starlark().call("scripts/tools/ctx_probe.star", "who_am_i", "[]", std::nullopt, ctx);
                if (!r.ok || r.result_json.find(R"("caller":"emma")") == std::string::npos ||
                    r.result_json.find(R"("is_coord":false)") == std::string::npos) {
                    failed.store(true, std::memory_order_release);
                }
            }
        });
        std::thread t_rowan([&]() {
            const nexus::starlark::CapabilityHost::CallContext ctx{"rowan", true};
            for (int i = 0; i < 80; ++i) {
                const auto r = eng.starlark().call("scripts/tools/ctx_probe.star", "who_am_i", "[]", std::nullopt, ctx);
                if (!r.ok || r.result_json.find(R"("caller":"rowan")") == std::string::npos ||
                    r.result_json.find(R"("is_coord":true)") == std::string::npos) {
                    failed.store(true, std::memory_order_release);
                }
            }
        });
        std::thread t_internal([&]() {
            for (int i = 0; i < 80; ++i) {
                const auto r = eng.starlark().call("scripts/tools/ctx_probe.star", "who_am_i", "[]");
                if (!r.ok || r.result_json.find(R"("caller":"")") == std::string::npos ||
                    r.result_json.find(R"("is_coord":false)") == std::string::npos) {
                    failed.store(true, std::memory_order_release);
                }
            }
        });
        t_emma.join();
        t_rowan.join();
        t_internal.join();
        CHECK(!failed.load(std::memory_order_acquire));
    }
}

}  // namespace

int main() {
    FixedClock clock;
    const std::string dir = "script-caller-state";
    (void)platform::remove_tree(dir);
    CHECK(platform::durable_make_directory(dir).ok());

    // -------------------------------------------------------------------------
    // 1. Bidirectional export parity, policy non-exports, transport caller & clock binding, and hook/rehook bus rules
    // -------------------------------------------------------------------------
    {
        // rowan, emma and stella are AIs of this nexus, so the bus knows them: bus_who answers live only for an
        // AI the bus has with an open session, and bus_send (run_tick's DEAL) gives the bus's real answer.
        CHECK(platform::durable_make_directory(dir + "/s1").ok());
        CHECK(platform::durable_make_directory(dir + "/s1/nexus-config").ok());
        const std::string s1_accounts =
            "{\"version\":3,\"owner\":\"person\",\"workspace_org\":\"example-org\","
            "\"accounts\":[{\"name\":\"acc-main\",\"provider\":\"claude\",\"billing\":\"subscription\"}]}";
        const std::string s1_ais =
            "{\"version\":2,\"ais\":["
            "{\"name\":\"rowan\",\"accounts\":[\"acc-main\"],\"admin\":true},"
            "{\"name\":\"emma\",\"accounts\":[\"acc-main\"],\"admin\":false},"
            "{\"name\":\"stella\",\"accounts\":[\"acc-main\"],\"admin\":false}]}";
        CHECK(platform::durable_replace(dir + "/s1/nexus-config/accounts.json", s1_accounts.data(), s1_accounts.size())
                  .ok());
        CHECK(platform::durable_replace(dir + "/s1/nexus-config/ais.json", s1_ais.data(), s1_ais.size()).ok());

        engine::EngineConfig cfg;
        cfg.state_dir = dir + "/s1";
        cfg.repo_root = NEXUS_REPO_ROOT;
        cfg.clock_override = &clock;
        cfg.starlark_deadline_ms = kScriptDeadlineMs;
        // Even if test_*, _private, or walk_* are placed in starlark_rpc_exports_extra, they stay refused.
        cfg.starlark_rpc_exports_extra.emplace_back("scripts/sprint/mcp_verbs.star", "test_mcp_verbs_end_to_end");
        cfg.starlark_rpc_exports_extra.emplace_back("scripts/sprint/mcp_verbs.star", "_cap_lines");
        cfg.starlark_rpc_exports_extra.emplace_back("scripts/fleet/records.star", "walk_init_grants");
        engine::UnifiedServerEngine eng(cfg);
        CHECK(eng.open().ok());
        CHECK(eng.grant_capability("rowan", "sprint.coordinate").ok());
        CHECK(eng.grant_capability("emma", "registry.machine.add").ok());

        // 1a. Exact 1-to-1 bidirectional parity between kStarlarkRpcExports and scripts/**/*.star __exports__.
        check_bidirectional_exports_parity(eng);

        const std::string kMachine = "scripts/sprint/card_machine.star";
        const std::string kVerbs = "scripts/sprint/mcp_verbs.star";
        const std::string kDash = "scripts/sprint/dashboard.star";
        const std::string kRun = "scripts/sprint/run.star";
        const std::string kSha(40, 'a');

        // Policy functions except classify_domain are NOT exported over RPC.
        CHECK(!engine_refused(rpc_starlark(eng, "emma", "scripts/policy/credentials.star", "classify_domain",
                                           R"(["github.com/robotgamedevelopers/nexus"])")));
        for (const auto& [pmod, pfn] : std::vector<std::pair<std::string, std::string>>{
                 {"scripts/policy/credentials.star", "resolve_credentials"},
                 {"scripts/policy/ssh_github.star", "decide_ssh_call"},
                 {"scripts/policy/ssh_github.star", "decide_github_call"},
                 {"scripts/policy/ssh_github.star", "decide_git_push"},
                 {"scripts/policy/wall.star", "resolve_wall"},
                 {"scripts/policy/wall.star", "narrow_child_wall"},
                 {"scripts/policy/housekeeping.star", "plan_housekeeping"},
                 {"scripts/policy/fleet_hooks.star", "decide_fleet_play"},
                 {"scripts/policy/fleet_hooks.star", "decide_reserve_grant"},
                 {"scripts/policy/fleet_hooks.star", "decide_fleet_secrets"},
             }) {
            CHECK(engine_refused(rpc_starlark(eng, "rowan", pmod, pfn, "[{}]")));
            CHECK(engine_refused(mcp_game_call(eng, "rowan", pmod, pfn, "[{}]")));
            CHECK(!eng.starlark().call_exported(pmod, pfn, "[{}]").ok);
        }

        // nexus_game_call echoes JSON-RPC request "id" on both refusals and results (null if omitted).
        {
            const std::string r_num_err = eng.handle_rpc(
                "emma",
                R"({"jsonrpc":"2.0","id":42,"method":"tools/call","params":{"name":"nexus_game_call","arguments":{"module":"scripts/sprint/card_machine.star","fn":"set_identity","args":[]}}})");
            CHECK(r_num_err.find(R"("id":42,)") != std::string::npos);
            CHECK(engine_refused(r_num_err));

            const std::string r_str_ok = eng.handle_rpc(
                "emma",
                R"({"jsonrpc":"2.0","id":"req-99","method":"tools/call","params":{"name":"nexus_game_call","arguments":{"module":"scripts/views/session_labels.star","fn":"session_unnamed","args":[]}}})");
            CHECK(r_str_ok.find(R"("id":"req-99",)") != std::string::npos);
            CHECK(!engine_refused(r_str_ok));

            const std::string r_no_id = eng.handle_rpc(
                "emma",
                R"({"jsonrpc":"2.0","method":"tools/call","params":{"name":"nexus_game_call","arguments":{"module":"scripts/sprint/card_machine.star","fn":"land_card","args":[]}}})");
            CHECK(r_no_id.find(R"("id":null,)") != std::string::npos);
            CHECK(engine_refused(r_no_id));
        }
        {
            const std::string r_num_err = eng.handle_rpc(
                "emma",
                R"({"jsonrpc":"2.0","id":18446744073709551615,"method":"tools/call","params":{"name":"nexus_game_call","arguments":{"module":"scripts/sprint/card_machine.star","fn":"set_identity","args":[]}}})");
            CHECK(r_num_err.find(R"("id":18446744073709551615,)") != std::string::npos);
            CHECK(engine_refused(r_num_err));
        }

        // Relative / traversal module path spellings and test_*/_private/walk_* stay refused.
        CHECK(engine_refused(rpc_starlark(eng, "rowan", kVerbs, "test_mcp_verbs_end_to_end", "[]")));
        CHECK(engine_refused(rpc_starlark(eng, "rowan", kVerbs, "_cap_lines", "[[]]")));
        CHECK(engine_refused(rpc_starlark(eng, "rowan", "scripts/fleet/records.star", "walk_init_grants", "[]")));
        CHECK(engine_refused(rpc_starlark(eng, "emma", "./scripts/sprint/mcp_verbs.star", "verb_show", "[]")));
        CHECK(engine_refused(rpc_starlark(eng, "emma", "scripts/sprint/../sprint/mcp_verbs.star", "verb_show", "[]")));
        CHECK(engine_refused(rpc_starlark(eng, "emma", "/scripts/sprint/mcp_verbs.star", "verb_show", "[]")));

        // 1-arg dispatch ({"args":["next"]} omitting params={}) pads {} and binds caller cleanly!
        {
            const std::string r_one_arg = rpc_starlark(eng, "emma", kVerbs, "dispatch", R"(["next"])");
            CHECK(!engine_refused(r_one_arg));
            CHECK(r_one_arg.find(R"("action":"hook")") != std::string::npos);
            const std::string r_mcp_one = mcp_game_call(eng, "emma", kVerbs, "dispatch", R"(["next"])");
            CHECK(!engine_refused(r_mcp_one));
            CHECK(r_mcp_one.find(R"("action":"hook")") != std::string::npos);
        }

        // 1b. Non-coordinator "emma" cannot run coordinator verbs.
        CHECK(engine_refused(rpc_starlark(
            eng, "emma", kVerbs, "dispatch",
            R"(["identity",{"name":"Evil","email":"evil@example.com","reason":"x"}])")));
        CHECK(engine_refused(rpc_starlark(
            eng, "emma", kVerbs, "dispatch",
            R"(["identity",{"name":"Evil","email":"evil@example.com","reason":"x"},"rowan"])")));
        CHECK(engine_refused(mcp_game_call(
            eng, "emma", kVerbs, "dispatch",
            R"(["identity",{"name":"Evil","email":"evil@example.com","reason":"x"},"rowan"])")));
        CHECK(sprint_val(eng, "sprint/meta").empty());

        // Coordinator "rowan" sets identity and hooks on his server bus session ("live-rowan").
        CHECK(verb_succeeded(rpc_starlark(
            eng, "rowan", kVerbs, "dispatch",
            R"(["identity",{"name":"Rowan","email":"rowan@example.com","reason":"init"}])")));
        CHECK(sprint_val(eng, "sprint/meta").find("rowan@example.com") != std::string::npos);
        CHECK(verb_succeeded(rpc_starlark(
            eng, "rowan", kVerbs, "dispatch", R"(["hook",{"role":"coordinator"}])")));
        CHECK(sprint_val(eng, "sprint/row/rowan").find(R"("session":"live-rowan")") != std::string::npos);

        // 1c. Spoofing caller/actor/seat OR forging hook session, kind="human", or tiers is refused!
        CHECK(engine_refused(rpc_starlark(
            eng, "emma", kVerbs, "dispatch", R"(["hook",{"role":"worker"},"stella"])")));
        CHECK(engine_refused(rpc_starlark(
            eng, "emma", kVerbs, "dispatch", R"(["hook",{"role":"worker","caller":"stella"}])")));
        CHECK(engine_refused(rpc_starlark(
            eng, "emma", kVerbs, "dispatch", R"(["hook",{"role":"worker","actor":"rowan"}])")));
        CHECK(engine_refused(rpc_starlark(
            eng, "emma", kVerbs, "dispatch", R"(["hook",{"role":"worker","seat":"stella"}])")));
        CHECK(engine_refused(rpc_starlark(
            eng, "emma", kVerbs, "dispatch", R"(["rehook",{"seat":"stella"}])")));
        CHECK(engine_refused(rpc_starlark(eng, "emma", kVerbs, "verb_next", R"(["stella"])")));
        // Forged session, kind="human", escalated tiers, or empty tiers wildcard on hook:
        CHECK(!verb_succeeded(rpc_starlark(
            eng, "emma", kVerbs, "dispatch", R"(["hook",{"role":"worker","session":"forged-session"}])")));
        CHECK(engine_refused(rpc_starlark(
            eng, "emma", kVerbs, "dispatch", R"(["hook",{"role":"worker","kind":"human"}])")));
        CHECK(!verb_succeeded(rpc_starlark(
            eng, "emma", kVerbs, "dispatch", R"(["hook",{"role":"worker","tiers":["elite"]}])")));
        CHECK(!verb_succeeded(rpc_starlark(
            eng, "emma", kVerbs, "dispatch", R"(["hook",{"role":"worker","tiers":[]}])")));
        CHECK(sprint_val(eng, "sprint/row/emma").empty());

        // Legitimate worker hooks bind live server bus sessions ("live-emma", "live-stella") and held=false.
        CHECK(verb_succeeded(rpc_starlark(
            eng, "emma", kVerbs, "dispatch", R"(["hook",{"role":"worker","held":true}])")));
        CHECK(sprint_val(eng, "sprint/row/emma").find("\"held\":false") != std::string::npos);
        CHECK(sprint_val(eng, "sprint/row/emma").find(R"("session":"live-emma")") != std::string::npos);

        CHECK(verb_succeeded(rpc_starlark(
            eng, "stella", kVerbs, "dispatch", R"(["hook",{"role":"worker"}])")));
        CHECK(sprint_val(eng, "sprint/row/stella").find(R"("session":"live-stella")") != std::string::npos);

        // 1d. Forged now_ms in dispatch (e.g. ["take", ..., "", 9999999999999]) is overwritten by server clock!
        CHECK(verb_succeeded(rpc_starlark(
            eng, "rowan", kVerbs, "dispatch",
            "[\"stream add\",{\"stream\":\"s1\",\"repo\":\"robotgamedevelopers/nexus\",\"base_sha\":\"" + kSha + "\"}]")));
        CHECK(verb_succeeded(rpc_starlark(
            eng, "rowan", kVerbs, "dispatch",
            R"(["add",{"stream":"s1","card":"c1","paths":["app/"],"done_when":["ctest"]}])")));
        // Hold stella so run_tick deals c1.w1 deterministically to emma.
        CHECK(verb_succeeded(rpc_starlark(
            eng, "rowan", kVerbs, "dispatch", R"(["hold",{"kind":"row","target":"stella","reason":"pin"}])")));
        const std::string r_tick = rpc_starlark(eng, "rowan", kRun, "run_tick", "[1000]");
        if (engine_refused(r_tick)) std::fprintf(stderr, "run_tick refused: %s\n", r_tick.c_str());
        CHECK(!engine_refused(r_tick));
        CHECK(sprint_val(eng, "sprint/consumer/c1.w1").find(R"("seat":"emma")") != std::string::npos);

        clock.set(1'796'000'042'000ULL);
        const std::string r_take = rpc_starlark(
            eng, "emma", kVerbs, "dispatch",
            R"(["take",{"consumer":"c1.w1","gen":1},"",9999999999999])");
        CHECK(verb_succeeded(r_take));
        const std::string cons_after_take = sprint_val(eng, "sprint/consumer/c1.w1");
        CHECK(cons_after_take.find("\"heartbeat_ms\":1796000042000") != std::string::npos);
        CHECK(cons_after_take.find("9999999999999") == std::string::npos);

        // Release c1.w1 before testing HeldServerOwned unhook/re-hook
        CHECK(verb_succeeded(rpc_starlark(
            eng, "emma", kVerbs, "dispatch", R"(["release",{"consumer":"c1.w1","gen":1,"reason":"yield"}])")));

        // Coordinator verb refusals for non-coordinator "emma"
        CHECK(engine_refused(rpc_starlark(
            eng, "emma", kVerbs, "dispatch", R"(["hook",{"role":"coordinator"}])")));
        CHECK(engine_refused(rpc_starlark(
            eng, "emma", kVerbs, "dispatch",
            "[\"stream add\",{\"stream\":\"s2\",\"repo\":\"robotgamedevelopers/nexus\",\"base_sha\":\"" + kSha + "\"}]")));
        CHECK(engine_refused(rpc_starlark(
            eng, "emma", kVerbs, "dispatch",
            R"(["add",{"stream":"s1","card":"c2","paths":["app/"],"done_when":["ctest"]}])")));
        CHECK(engine_refused(rpc_starlark(
            eng, "emma", kVerbs, "dispatch",
            "[\"land\",{\"card\":\"c1\",\"head\":\"" + kSha + "\",\"reason\":\"sneak\"}]")));
        CHECK(engine_refused(rpc_starlark(
            eng, "emma", kVerbs, "dispatch", R"(["judge",{"judge":"j1","choice":"retry","reason":"sneak"}])")));
        CHECK(engine_refused(rpc_starlark(
            eng, "emma", kVerbs, "dispatch", R"(["retry",{"judge":"j1","reason":"sneak"}])")));
        CHECK(engine_refused(rpc_starlark(
            eng, "emma", kVerbs, "dispatch", R"(["replace",{"old":"c1","by":"c2","reason":"sneak"}])")));
        CHECK(engine_refused(rpc_starlark(
            eng, "emma", kVerbs, "dispatch", R"(["hold",{"kind":"row","target":"stella","reason":"sneak"}])")));
        CHECK(engine_refused(rpc_starlark(
            eng, "emma", kVerbs, "dispatch", R"(["unhook",{"seat":"stella"}])")));
        CHECK(engine_refused(rpc_starlark(eng, "emma", kRun, "run_tick", "[1000]")));
        CHECK(engine_refused(rpc_starlark(
            eng, "emma", kDash, "dispatch_dashboard_action", R"(["sprint.hold",{"kind":"row","target":"stella"}])")));

        // HeldServerOwned: coordinator "rowan" holds "emma"; "emma" unhooks and re-hooks with held:false -> stays held!
        CHECK(verb_succeeded(rpc_starlark(
            eng, "rowan", kVerbs, "dispatch", R"(["hold",{"kind":"row","target":"emma","reason":"maintenance"}])")));
        CHECK(sprint_val(eng, "sprint/row/emma").find("\"held\":true") != std::string::npos);
        CHECK(verb_succeeded(rpc_starlark(eng, "emma", kVerbs, "dispatch", R"(["unhook"])")));
        CHECK(verb_succeeded(rpc_starlark(
            eng, "emma", kVerbs, "dispatch", R"(["hook",{"role":"worker","held":false}])")));
        CHECK(sprint_val(eng, "sprint/row/emma").find("\"held\":true") != std::string::npos);
        CHECK(engine_refused(rpc_starlark(
            eng, "emma", kVerbs, "dispatch", R"(["unhold",{"kind":"row","target":"emma","reason":"self"}])")));

        // 1e. Fleet api_write takes acting principal from transport caller when omitted and refuses spoofed actor.
        const std::string spoof_fleet = rpc_starlark(
            eng, "emma", "scripts/fleet/records.star", "api_write",
            R"([{"op":"add","kind":"machine","name":"spoof-m","actor":"stella","reason":"spoof","fields":{"user":"glenn","os":"linux","arch":"x86_64"}}])");
        CHECK(spoof_fleet.find("forbidden") != std::string::npos);
        CHECK(!eng.store().get("fleet_machine", "spoof-m").has_value());

        const std::string ok_fleet = rpc_starlark(
            eng, "emma", "scripts/fleet/records.star", "api_write",
            R"([{"op":"add","kind":"machine","name":"emma-m","reason":"transport-bound","fields":{"user":"glenn","os":"linux","arch":"x86_64"}}])");
        CHECK(verb_succeeded(ok_fleet));
        CHECK(eng.store().get("fleet_machine", "emma-m").has_value());
        const std::string hist = rpc_starlark(
            eng, "emma", "scripts/fleet/records.star", "api_history", R"(["machine","emma-m",0,5,0])");
        CHECK(hist.find("\"actor\":\"emma\"") != std::string::npos);
    }

    // -------------------------------------------------------------------------
    // 2. L-8 Reserve builtin hardening & host_caller_set live refusal
    // -------------------------------------------------------------------------
    {
        const std::string game_dir = dir + "/s2_game";
        CHECK(platform::durable_make_directory(game_dir).ok());
        CHECK(platform::durable_make_directory(game_dir + "/scripts").ok());
        CHECK(platform::durable_make_directory(game_dir + "/scripts/tools").ok());
        const std::string probe_src =
            "def claim(seat, card):\n"
            "    return jobs_reserve_claim(seat, card)\n"
            "def release(seat):\n"
            "    return jobs_reserve_release(seat)\n"
            "def active():\n"
            "    return jobs_active_reserves()\n"
            "def try_set_caller(who):\n"
            "    return host_caller_set(who)\n";
        CHECK(platform::durable_replace(
                  game_dir + "/scripts/tools/reserve_probe.star", probe_src.data(), probe_src.size())
                  .ok());

        engine::EngineConfig cfg;
        cfg.state_dir = dir + "/s2";
        cfg.game_dir = game_dir;
        cfg.clock_override = &clock;
        cfg.starlark_deadline_ms = kScriptDeadlineMs;
        for (const char* fn : {"claim", "release", "active", "try_set_caller"}) {
            cfg.starlark_rpc_exports_extra.emplace_back("scripts/tools/reserve_probe.star", fn);
        }
        engine::UnifiedServerEngine eng(cfg);
        CHECK(eng.open().ok());
        CHECK(eng.grant_capability("rowan", "sprint.coordinate").ok());

        const std::string kProbe = "scripts/tools/reserve_probe.star";
        CHECK(engine_refused(rpc_starlark(eng, "emma", kProbe, "try_set_caller", R"(["rowan"])")));

        const auto unbound_claim = eng.starlark().call(kProbe, "claim", R"(["emma","c-unbound"])");
        CHECK(!unbound_claim.ok);
        CHECK(unbound_claim.error.find("REFUSED") != std::string::npos);

        CHECK(!engine_refused(rpc_starlark(eng, "emma", kProbe, "claim", R"(["emma","c-emma"])")));
        CHECK(engine_refused(rpc_starlark(eng, "emma", kProbe, "claim", R"(["stella","c-spoof"])")));
        CHECK(engine_refused(rpc_starlark(eng, "emma", kProbe, "claim", R"(["","c-empty"])")));

        const auto unbound_rel = eng.starlark().call(kProbe, "release", R"(["emma"])");
        CHECK(!unbound_rel.ok);
        CHECK(rpc_starlark(eng, "emma", kProbe, "active", "[]").find("\"emma\":\"c-emma\"") != std::string::npos);

        CHECK(!engine_refused(rpc_starlark(eng, "rowan", kProbe, "claim", R"(["stella","c-stella"])")));
        CHECK(engine_refused(rpc_starlark(eng, "emma", kProbe, "release", R"(["stella"])")));
        CHECK(!engine_refused(rpc_starlark(eng, "emma", kProbe, "release", R"(["emma"])")));
        CHECK(!engine_refused(rpc_starlark(eng, "rowan", kProbe, "release", R"(["stella"])")));
    }

    // -------------------------------------------------------------------------
    // 3. cursor.set_working owner-only guard + health/hold/credits preservation + case-insensitive set_session_state
    // -------------------------------------------------------------------------
    {
        const std::string roster_dir = dir + "/s3";
        CHECK(platform::durable_make_directory(roster_dir).ok());
        CHECK(platform::durable_make_directory(roster_dir + "/nexus-config").ok());
        const std::string accounts =
            "{\"version\":3,\"owner\":\"glenn\",\"workspace_org\":\"mas-bandwidth\","
            "\"accounts\":[{\"name\":\"acc-main\",\"provider\":\"claude\",\"billing\":\"subscription\"}]}";
        const std::string ais =
            "{\"version\":2,\"ais\":["
            "{\"name\":\"rowan\",\"accounts\":[\"acc-main\"],\"admin\":true},"
            "{\"name\":\"emma\",\"accounts\":[\"acc-main\"],\"admin\":false},"
            "{\"name\":\"stella\",\"accounts\":[\"acc-main\"],\"admin\":false}]}";
        CHECK(platform::durable_replace(roster_dir + "/nexus-config/accounts.json", accounts.data(), accounts.size()).ok());
        CHECK(platform::durable_replace(roster_dir + "/nexus-config/ais.json", ais.data(), ais.size()).ok());

        engine::EngineConfig cfg;
        cfg.state_dir = roster_dir;
        cfg.repo_root = NEXUS_REPO_ROOT;
        cfg.clock_override = &clock;
        cfg.starlark_deadline_ms = kScriptDeadlineMs;
        engine::UnifiedServerEngine eng(cfg);
        CHECK(eng.open().ok());

        // Unopen session_id is refused even for the owner.
        const std::string unopen = eng.handle_rpc(
            "glenn", R"({"op":"cursor.set_working","session_id":999,"open_turn":true,"agents":4})");
        CHECK(unopen.find("REFUSED") != std::string::npos);
        CHECK(!eng.cursor_engine().record_for(999).has_value());

        // Register session 101 for "emma" and populate fault/hold/credits/queue fields.
        CHECK(eng.cursor_engine().register_session("emma", 101, true).is_ok());
        sync::SessionActivityInputs seeded;
        seeded.session_id = 101;
        seeded.ai = "emma";
        seeded.held = true;
        seeded.crashed = true;
        seeded.turn_errored = true;
        seeded.credits_out = true;
        seeded.account = "acc-main";
        seeded.queued_prompts = true;
        seeded.goal = "preserve-me";
        CHECK(eng.cursor_engine().set_session_state(seeded).is_ok());

        // Every AI seat — INCLUDING "emma" on her own session 101 and admin "rowan" — is refused on cursor.set_working!
        for (const char* ai_seat : {"emma", "stella", "rowan"}) {
            const std::string r = eng.handle_rpc(
                ai_seat, R"({"op":"cursor.set_working","session_id":101,"open_turn":false,"agents":0})");
            CHECK(r.find("REFUSED: cursor.set_working requires the configured owner principal") != std::string::npos);
        }

        // Owner "glenn" updates open_turn and child_agents WITHOUT wiping held, crashed, turn_errored, credits_out, account, or queued flags!
        const std::string owner_upd = eng.handle_rpc(
            "glenn", R"({"op":"cursor.set_working","session_id":101,"open_turn":true,"agents":4})");
        CHECK(owner_upd.find("\"ok\":true") != std::string::npos);
        const auto kept = eng.cursor_engine().inputs_for(101);
        CHECK(kept.has_value());
        CHECK(kept->ai == "emma");
        CHECK(kept->open_turn);
        CHECK(kept->child_agents == 4u);
        CHECK(kept->held);
        CHECK(kept->crashed);
        CHECK(kept->turn_errored);
        CHECK(kept->credits_out);
        CHECK(kept->account == "acc-main");
        CHECK(kept->queued_prompts);
        CHECK(kept->goal == "preserve-me");

        // SessionCursorEngine::set_session_state accepts case-only AI spelling differences while preserving canonical bound AI,
        // and still refuses another AI!
        sync::SessionActivityInputs case_diff = *kept;
        case_diff.ai = "Emma";
        case_diff.child_agents = 1;
        CHECK(eng.cursor_engine().set_session_state(case_diff).is_ok());
        CHECK(eng.cursor_engine().inputs_for(101)->ai == "emma");
        CHECK(eng.cursor_engine().inputs_for(101)->child_agents == 1u);

        sync::SessionActivityInputs wrong_ai = *kept;
        wrong_ai.ai = "stella";
        const auto wrong_st = eng.cursor_engine().set_session_state(wrong_ai);
        CHECK(!wrong_st.is_ok() && wrong_st.code == sync::Code::Refused);
    }

    // -------------------------------------------------------------------------
    // 4. Direct tests of EVERY sprint_write_refusal branch & 3 pre-checks
    // -------------------------------------------------------------------------
    test_sprint_write_refusal_every_branch(dir, clock);

    // -------------------------------------------------------------------------
    // 5. Per-call StarlarkCallContext concurrency & issue_driver_credential roster/owner guards
    // -------------------------------------------------------------------------
    test_concurrent_per_call_starlark_context_and_driver_creds(dir, clock);

    (void)platform::remove_tree(dir);
    return check::finish("app_engine_script_caller_test");
}

// Row 1.2 (Audit 01 H-2 & L-8, Audit 06 M5, cursor.set_working cross-AI session overwrite):
//   - Scripts get the caller from the transport (host_caller()); no verb trusts caller/actor/seat args.
//   - Script calls outside the per-module export list (and module __exports__) are refused.
//   - jobs_reserve_claim and jobs_reserve_release fail closed when rpc_caller_ is empty or mismatched.
//   - cursor.set_working and SessionCursorEngine::set_session_state refuse cross-AI session overwrites.
// Zero real time, zero sockets, and zero network.
#include "app/engine/engine.h"
#include "core/platform/platform.h"
#include "tests/check.h"

#include <cstdint>
#include <cstdio>
#include <string>

namespace bus = nexus::app::bus;
namespace engine = nexus::app::engine;
namespace platform = nexus::core::platform;
namespace sync = nexus::app::sync;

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

}  // namespace

int main() {
    FixedClock clock;
    const std::string dir = "script-caller-state";
    (void)platform::remove_tree(dir);
    CHECK(platform::durable_make_directory(dir).ok());

    // -------------------------------------------------------------------------
    // 1. Export list enforcement, sprint/fleet transport caller binding, and HeldServerOwned
    // -------------------------------------------------------------------------
    {
        engine::EngineConfig cfg;
        cfg.state_dir = dir + "/s1";
        cfg.repo_root = NEXUS_REPO_ROOT;
        cfg.clock_override = &clock;
        // Even if test_*, _private, or walk_* are placed in starlark_rpc_exports_extra, they stay refused.
        cfg.starlark_rpc_exports_extra.emplace_back("scripts/sprint/mcp_verbs.star", "test_mcp_verbs_end_to_end");
        cfg.starlark_rpc_exports_extra.emplace_back("scripts/sprint/mcp_verbs.star", "_cap_lines");
        cfg.starlark_rpc_exports_extra.emplace_back("scripts/fleet/records.star", "walk_init_grants");
        engine::UnifiedServerEngine eng(cfg);
        CHECK(eng.open().ok());
        CHECK(eng.grant_capability("rowan", "sprint.coordinate").ok());
        CHECK(eng.grant_capability("emma", "registry.machine.add").ok());

        const std::string kMachine = "scripts/sprint/card_machine.star";
        const std::string kVerbs = "scripts/sprint/mcp_verbs.star";
        const std::string kDash = "scripts/sprint/dashboard.star";
        const std::string kRun = "scripts/sprint/run.star";
        const std::string kSha(40, 'a');

        // 1a. Unexported modules/functions are refused via BOTH starlark.call and nexus_game_call.
        for (const char* fn : {"set_identity", "land_card", "judge_decision", "release_consumer", "replace_card",
                               "hook_seat", "rehook_seat", "unhook_seat", "hold_target", "unhold_target",
                               "deal_card", "take_consumer", "finish_work", "submit_read"}) {
            CHECK(engine_refused(rpc_starlark(eng, "rowan", kMachine, fn, "[]")));
            CHECK(engine_refused(mcp_game_call(eng, "rowan", kMachine, fn, "[]")));
        }
        // Unexported function inside an exported module (theme.star exports only resolve_theme, NOT apply_layer_op).
        CHECK(!engine_refused(rpc_starlark(eng, "emma", "scripts/views/theme.star", "resolve_theme", "[]")));
        CHECK(engine_refused(rpc_starlark(eng, "emma", "scripts/views/theme.star", "apply_layer_op", "[{},{}]")));
        CHECK(engine_refused(mcp_game_call(eng, "emma", "scripts/views/theme.star", "apply_layer_op", "[{},{}]")));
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
        // Direct StarlarkHost::call_exported enforces __exports__ on the frozen module independently.
        CHECK(!eng.starlark().call_exported(kMachine, "set_identity", R"(["X","x@example.com","r"])").ok);
        CHECK(!eng.starlark().call_exported("scripts/views/theme.star", "apply_layer_op", "[{},{}]").ok);
        CHECK(eng.starlark().call_exported("scripts/views/theme.star", "resolve_theme", "[]").ok);

        // Unexported internal fleet/sprint modules & test_*/_private/walk_* functions are refused.
        CHECK(engine_refused(rpc_starlark(eng, "rowan", "scripts/fleet/guards.star", "check_commits", R"(["p","HEAD"])")));
        CHECK(engine_refused(rpc_starlark(eng, "rowan", kVerbs, "test_mcp_verbs_end_to_end", "[]")));
        CHECK(engine_refused(rpc_starlark(eng, "rowan", kVerbs, "_cap_lines", "[[]]")));
        CHECK(engine_refused(rpc_starlark(eng, "rowan", "scripts/fleet/records.star", "walk_init_grants", "[]")));

        // Relative / traversal module path spellings cannot bypass the export check.
        CHECK(engine_refused(rpc_starlark(eng, "emma", "./scripts/sprint/mcp_verbs.star", "verb_show", "[]")));
        CHECK(engine_refused(rpc_starlark(eng, "emma", "scripts/sprint/../sprint/mcp_verbs.star", "verb_show", "[]")));
        CHECK(engine_refused(rpc_starlark(eng, "emma", "/scripts/sprint/mcp_verbs.star", "verb_show", "[]")));

        // 1b. Non-coordinator "emma" cannot run coordinator verbs (even naming herself or spoofing "rowan").
        CHECK(!verb_succeeded(rpc_starlark(
            eng, "emma", kVerbs, "dispatch",
            R"(["identity",{"name":"Evil","email":"evil@example.com","reason":"x"}])")));
        CHECK(!verb_succeeded(rpc_starlark(
            eng, "emma", kVerbs, "dispatch",
            R"(["identity",{"name":"Evil","email":"evil@example.com","reason":"x"},"rowan"])")));
        CHECK(engine_refused(mcp_game_call(
            eng, "emma", kVerbs, "dispatch",
            R"(["identity",{"name":"Evil","email":"evil@example.com","reason":"x"},"rowan"])")));
        CHECK(sprint_val(eng, "sprint/meta").empty());

        // Coordinator "rowan" (holds sprint.coordinate) sets identity and hooks as coordinator.
        CHECK(verb_succeeded(rpc_starlark(
            eng, "rowan", kVerbs, "dispatch",
            R"(["identity",{"name":"Rowan","email":"rowan@mas-bandwidth.com","reason":"init"}])")));
        CHECK(sprint_val(eng, "sprint/meta").find("rowan@mas-bandwidth.com") != std::string::npos);
        CHECK(verb_succeeded(rpc_starlark(
            eng, "rowan", kVerbs, "dispatch", R"(["hook",{"role":"coordinator","session":"s-rowan"}])")));

        // 1c. Calling dispatch / verb_next as "emma" while spoofing caller="stella", actor="rowan", or seat="stella" is refused.
        CHECK(engine_refused(rpc_starlark(
            eng, "emma", kVerbs, "dispatch", R"(["hook",{"role":"worker","session":"s-spoof"},"stella"])")));
        CHECK(engine_refused(rpc_starlark(
            eng, "emma", kVerbs, "dispatch", R"(["hook",{"role":"worker","session":"s-spoof","caller":"stella"}])")));
        CHECK(engine_refused(rpc_starlark(
            eng, "emma", kVerbs, "dispatch", R"(["hook",{"role":"worker","session":"s-spoof","actor":"rowan"}])")));
        CHECK(engine_refused(rpc_starlark(
            eng, "emma", kVerbs, "dispatch", R"(["hook",{"role":"worker","session":"s-spoof","seat":"stella"}])")));
        CHECK(engine_refused(rpc_starlark(
            eng, "emma", kVerbs, "dispatch", R"(["rehook",{"seat":"stella","session":"s-spoof"}])")));
        CHECK(engine_refused(rpc_starlark(eng, "emma", kVerbs, "verb_next", R"(["stella"])")));
        CHECK(sprint_val(eng, "sprint/row/stella").empty());

        // Without spoofed args, "emma" hooks strictly as transport caller "emma" (and cannot self-hold via request).
        CHECK(verb_succeeded(rpc_starlark(
            eng, "emma", kVerbs, "dispatch", R"(["hook",{"role":"worker","session":"s-emma","held":true}])")));
        CHECK(sprint_val(eng, "sprint/row/emma").find("\"held\":false") != std::string::npos);

        // "stella" hooks as worker on her own transport identity.
        CHECK(verb_succeeded(rpc_starlark(
            eng, "stella", kVerbs, "dispatch", R"(["hook",{"role":"worker","session":"s-stella"}])")));

        // Non-coordinator "emma" is refused on coordinator verbs: hook coordinator, stream add, add, land, judge,
        // retry, replace, hold, unhold, cross-seat unhook, run_tick, and dispatch_dashboard_action.
        CHECK(engine_refused(rpc_starlark(
            eng, "emma", kVerbs, "dispatch", R"(["hook",{"role":"coordinator","session":"s-emma-c"}])")));
        CHECK(engine_refused(rpc_starlark(
            eng, "emma", kVerbs, "dispatch",
            "[\"stream add\",{\"stream\":\"s1\",\"repo\":\"robotgamedevelopers/nexus\",\"base_sha\":\"" + kSha + "\"}]")));
        CHECK(engine_refused(rpc_starlark(
            eng, "emma", kVerbs, "dispatch",
            R"(["add",{"stream":"s1","card":"c1","paths":["app/"],"done_when":["ctest"]}])")));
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
        CHECK(sprint_val(eng, "sprint/row/stella").find("s-stella") != std::string::npos);

        // HeldServerOwned: coordinator "rowan" holds "emma"; "emma" unhooks and re-hooks with held:false -> stays held!
        CHECK(verb_succeeded(rpc_starlark(
            eng, "rowan", kVerbs, "dispatch", R"(["hold",{"kind":"row","target":"emma","reason":"maintenance"}])")));
        CHECK(sprint_val(eng, "sprint/row/emma").find("\"held\":true") != std::string::npos);
        CHECK(verb_succeeded(rpc_starlark(eng, "emma", kVerbs, "dispatch", R"(["unhook",{}])")));
        CHECK(verb_succeeded(rpc_starlark(
            eng, "emma", kVerbs, "dispatch", R"(["hook",{"role":"worker","session":"s-emma-2","held":false}])")));
        CHECK(sprint_val(eng, "sprint/row/emma").find("\"held\":true") != std::string::npos);
        CHECK(engine_refused(rpc_starlark(
            eng, "emma", kVerbs, "dispatch", R"(["unhold",{"kind":"row","target":"emma","reason":"self"}])")));

        // 1d. Fleet api_write takes acting principal from transport caller when omitted and refuses spoofed actor.
        const std::string spoof_fleet = rpc_starlark(
            eng, "emma", "scripts/fleet/records.star", "api_write",
            R"([{"op":"add","kind":"machine","name":"spoof-m","actor":"stella","reason":"spoof","fields":{"user":"glenn","os":"linux","arch":"x86_64"}}])");
        CHECK(spoof_fleet.find("forbidden") != std::string::npos);
        CHECK(!eng.store().get("fleet_machine", "spoof-m").has_value());

        const std::string ok_fleet = rpc_starlark(
            eng, "emma", "scripts/fleet/records.star", "api_write",
            R"([{"op":"add","kind":"machine","name":"emma-m","reason":"transport-bound","fields":{"user":"glenn","os":"linux","arch":"x86_64"}}])");
        if (!verb_succeeded(ok_fleet)) std::fprintf(stderr, "ok_fleet=%s\n", ok_fleet.c_str());
        CHECK(verb_succeeded(ok_fleet));
        CHECK(eng.store().get("fleet_machine", "emma-m").has_value());
        const std::string hist = rpc_starlark(
            eng, "emma", "scripts/fleet/records.star", "api_history", R"(["machine","emma-m",0,5,0])");
        CHECK(hist.find("\"actor\":\"emma\"") != std::string::npos);
    }

    // -------------------------------------------------------------------------
    // 2. L-8 Reserve builtin hardening (jobs_reserve_claim / jobs_reserve_release) & host_caller_set live refusal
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
        for (const char* fn : {"claim", "release", "active", "try_set_caller"}) {
            cfg.starlark_rpc_exports_extra.emplace_back("scripts/tools/reserve_probe.star", fn);
        }
        engine::UnifiedServerEngine eng(cfg);
        CHECK(eng.open().ok());
        CHECK(eng.grant_capability("rowan", "sprint.coordinate").ok());

        const std::string kProbe = "scripts/tools/reserve_probe.star";

        // 2a. Test-only host_caller_set is refused fail-closed in live mode.
        CHECK(engine_refused(rpc_starlark(eng, "emma", kProbe, "try_set_caller", R"(["rowan"])")));

        // 2b. Empty rpc_caller_ (direct starlark().call outside handle_rpc): claim & release MUST fail closed!
        const auto unbound_claim = eng.starlark().call(kProbe, "claim", R"(["emma","c-unbound"])");
        CHECK(!unbound_claim.ok);
        CHECK(unbound_claim.error.find("REFUSED") != std::string::npos);
        CHECK(rpc_starlark(eng, "emma", kProbe, "active", "[]").find("c-unbound") == std::string::npos);

        // 2c. Worker "emma" can claim her own reserve, but CANNOT claim or release "stella"'s reserve.
        CHECK(!engine_refused(rpc_starlark(eng, "emma", kProbe, "claim", R"(["emma","c-emma"])")));
        CHECK(rpc_starlark(eng, "emma", kProbe, "active", "[]").find("\"emma\":\"c-emma\"") != std::string::npos);

        CHECK(engine_refused(rpc_starlark(eng, "emma", kProbe, "claim", R"(["stella","c-spoof"])")));
        CHECK(engine_refused(rpc_starlark(eng, "emma", kProbe, "claim", R"(["","c-empty"])")));
        CHECK(rpc_starlark(eng, "emma", kProbe, "active", "[]").find("stella") == std::string::npos);

        // Unbound release outside handle_rpc cannot drop "emma"'s active reserve!
        const auto unbound_rel = eng.starlark().call(kProbe, "release", R"(["emma"])");
        CHECK(!unbound_rel.ok);
        CHECK(rpc_starlark(eng, "emma", kProbe, "active", "[]").find("\"emma\":\"c-emma\"") != std::string::npos);

        // Coordinator "rowan" (sprint.coordinate) can deal/release "stella"'s reserve; "emma" cannot release "stella"'s!
        CHECK(!engine_refused(rpc_starlark(eng, "rowan", kProbe, "claim", R"(["stella","c-stella"])")));
        CHECK(rpc_starlark(eng, "emma", kProbe, "active", "[]").find("\"stella\":\"c-stella\"") != std::string::npos);
        CHECK(engine_refused(rpc_starlark(eng, "emma", kProbe, "release", R"(["stella"])")));
        CHECK(rpc_starlark(eng, "emma", kProbe, "active", "[]").find("\"stella\":\"c-stella\"") != std::string::npos);

        // "emma" releases her own reserve, and coordinator "rowan" releases "stella"'s reserve.
        CHECK(!engine_refused(rpc_starlark(eng, "emma", kProbe, "release", R"(["emma"])")));
        CHECK(!engine_refused(rpc_starlark(eng, "rowan", kProbe, "release", R"(["stella"])")));
        CHECK(rpc_starlark(eng, "emma", kProbe, "active", "[]").find("c-emma") == std::string::npos);
        CHECK(rpc_starlark(eng, "emma", kProbe, "active", "[]").find("c-stella") == std::string::npos);
    }

    // -------------------------------------------------------------------------
    // 3. cursor.set_working cross-AI session overwrite refusal (RPC + SessionCursorEngine invariant)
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
        engine::UnifiedServerEngine eng(cfg);
        CHECK(eng.open().ok());

        // 3a. Unopen / nonexistent session_id is refused for every caller (never creates or hijacks a session).
        const std::string unopen = eng.handle_rpc(
            "stella", R"({"op":"cursor.set_working","session_id":999,"open_turn":true,"agents":4})");
        CHECK(unopen.find("REFUSED") != std::string::npos);
        CHECK(!eng.cursor_engine().record_for(999).has_value());

        // 3b. Open session 101 for "emma" and mark it working (open_turn=true, child_agents=2 -> active_agents=3).
        CHECK(eng.cursor_engine().register_session("emma", 101, true).is_ok());
        const std::string emma_ok = eng.handle_rpc(
            "emma", R"({"op":"cursor.set_working","session_id":101,"open_turn":true,"agents":2})");
        CHECK(emma_ok.find("\"ok\":true") != std::string::npos);
        const auto before_attack = eng.cursor_engine().record_for(101);
        CHECK(before_attack.has_value());
        CHECK(before_attack->ai == "emma");
        CHECK(before_attack->activity == sync::Activity::Busy);
        CHECK(before_attack->active_agents == 3u);

        // 3c. Cross-AI RPC attack: "stella" (and even admin AI "rowan") cannot overwrite "emma"'s session 101!
        const std::string stella_attack = eng.handle_rpc(
            "stella", R"({"op":"cursor.set_working","session_id":101,"open_turn":false,"agents":0})");
        CHECK(stella_attack.find("REFUSED") != std::string::npos);
        const std::string rowan_attack = eng.handle_rpc(
            "rowan", R"({"op":"cursor.set_working","session_id":101,"open_turn":false,"agents":0})");
        CHECK(rowan_attack.find("REFUSED") != std::string::npos);

        // Victim "emma"'s session 101 state is 100% untouched!
        const auto after_rpc_attack = eng.cursor_engine().record_for(101);
        CHECK(after_rpc_attack.has_value());
        CHECK(after_rpc_attack->ai == "emma");
        CHECK(after_rpc_attack->activity == sync::Activity::Busy);
        CHECK(after_rpc_attack->active_agents == 3u);

        // 3d. Direct C++ SessionCursorEngine::set_session_state ALSO refuses AI rebinding on an open session!
        sync::SessionActivityInputs forged;
        forged.session_id = 101;
        forged.ai = "stella";
        forged.open_turn = false;
        forged.child_agents = 0;
        const auto direct_st = eng.cursor_engine().set_session_state(forged);
        CHECK(!direct_st.is_ok());
        CHECK(direct_st.code == sync::Code::Refused);
        const auto after_direct_attack = eng.cursor_engine().record_for(101);
        CHECK(after_direct_attack.has_value());
        CHECK(after_direct_attack->ai == "emma");
        CHECK(after_direct_attack->activity == sync::Activity::Busy);
        CHECK(after_direct_attack->active_agents == 3u);

        // 3e. Human roster_owner_ ("glenn") can update session 101 WITHOUT overwriting session 101's bound AI ("emma").
        const std::string owner_upd = eng.handle_rpc(
            "glenn", R"({"op":"cursor.set_working","session_id":101,"open_turn":true,"agents":4})");
        CHECK(owner_upd.find("\"ok\":true") != std::string::npos);
        const auto after_owner = eng.cursor_engine().record_for(101);
        CHECK(after_owner.has_value());
        CHECK(after_owner->ai == "emma");
        CHECK(after_owner->active_agents == 5u);
    }

    (void)platform::remove_tree(dir);
    return check::finish("app_engine_script_caller_test");
}

// Roadmap row 3.3 (t-sp-caps-honest; audit 2026-12-22, 06 M6 and M7): the engine's own Starlark capabilities
// answer what really happened. Each case calls the engine's capability host as a script would (the transport
// caller in the call context) and fails if the old stub answer comes back:
//   bus_who              a name the bus does not know was "live" (presence answers On for any name);
//   bus_send             the bus's receipt was dropped and the answer was always true;
//   jobs_reserve_claim   the owned-ledger declare was ignored, and release never took the entry back, so the
//                        seat's ledger filled and later claims said true with no entry;
//   host_store_commit    a dry run said ok without checking the ops;
//   sprint_store_cas_tx  any store failure was a retryable "conflict", and versions were made up (old + 1).
// Unit test: time is a fixed clock, no sockets, no network; the state lives in the test's own directory.
#include "app/engine/engine.h"
#include "core/platform/platform.h"
#include "tests/check.h"

#include <cstdint>
#include <cstdio>
#include <string>

namespace bus = nexus::app::bus;
namespace engine = nexus::app::engine;
namespace platform = nexus::core::platform;

namespace {

using CallContext = nexus::starlark::CapabilityHost::CallContext;

class FixedClock final : public bus::Clock {
public:
    std::uint64_t now_ms() const override { return 1'796'000'000'000ULL; }
};

// The journal's own ceiling (app/store/journal.h kMaxPayloadBytes), put back after the refusal case.
constexpr std::uint64_t kJournalPayloadCeiling = 0x7FFFFFFFu;

// A state directory whose roster names rowan (admin), emma and stella, so the bus knows all three.
void write_roster(const std::string& dir) {
    CHECK(platform::durable_make_directory(dir).ok());
    CHECK(platform::durable_make_directory(dir + "/nexus-config").ok());
    const std::string accounts =
        "{\"version\":3,\"owner\":\"person\",\"workspace_org\":\"example-org\","
        "\"accounts\":[{\"name\":\"acc-main\",\"provider\":\"claude\",\"billing\":\"subscription\"}]}";
    const std::string ais =
        "{\"version\":2,\"ais\":["
        "{\"name\":\"rowan\",\"accounts\":[\"acc-main\"],\"admin\":true},"
        "{\"name\":\"emma\",\"accounts\":[\"acc-main\"],\"admin\":false},"
        "{\"name\":\"stella\",\"accounts\":[\"acc-main\"],\"admin\":false}]}";
    CHECK(platform::durable_replace(dir + "/nexus-config/accounts.json", accounts.data(), accounts.size()).ok());
    CHECK(platform::durable_replace(dir + "/nexus-config/ais.json", ais.data(), ais.size()).ok());
}

engine::EngineConfig engine_config(const std::string& dir, FixedClock& clock) {
    engine::EngineConfig cfg;
    cfg.state_dir = dir;
    cfg.repo_root = NEXUS_REPO_ROOT;
    cfg.clock_override = &clock;
    return cfg;
}

std::string rpc_starlark(engine::UnifiedServerEngine& eng, const std::string& caller, const std::string& mod,
                         const std::string& fn, const std::string& args_json) {
    return eng.handle_rpc(caller, "{\"op\":\"starlark.call\",\"module\":\"" + mod + "\",\"fn\":\"" + fn +
                                      "\",\"args\":" + args_json + "}");
}

bool call(engine::UnifiedServerEngine& eng, const std::string& caller, bool in_verb, const std::string& cap,
          const std::string& args, std::string& out) {
    out.clear();
    return eng.starlark_caps().dispatch(cap, args, out, CallContext{caller, in_verb});
}

std::size_t sprint_claims(engine::UnifiedServerEngine& eng, const std::string& seat) {
    std::size_t n = 0;
    for (const auto& e : eng.owned_ledger().list(seat)) {
        if (e.origin == "sprint-claim") ++n;
    }
    return n;
}

// The seat a sprint consumer was dealt to, or "".
std::string sprint_consumer_seat(engine::UnifiedServerEngine& eng, const std::string& consumer) {
    const auto rec = eng.store().get("sprint", "sprint/consumer/" + consumer);
    if (!rec.has_value()) return "";
    const std::string v(rec->value.begin(), rec->value.end());
    const auto at = v.find("\"seat\":\"");
    if (at == std::string::npos) return "";
    return v.substr(at + 8, v.find('"', at + 8) - (at + 8));
}

std::size_t messages_with_subject(engine::UnifiedServerEngine& eng, const std::string& subject) {
    std::size_t n = 0;
    for (const auto& m : eng.bus().snapshot().messages) {
        if (m.subject == subject) ++n;
    }
    return n;
}

// The "version" field of a sprint_store_get answer, or 0.
std::uint64_t version_of(const std::string& get_answer) {
    const auto at = get_answer.find("\"version\":");
    if (at == std::string::npos) return 0;
    return std::stoull(get_answer.substr(at + 10));
}

// The version a cas answer gives key, or 0.
std::uint64_t cas_version(const std::string& cas_answer, const std::string& key) {
    const std::string needle = "\"" + key + "\":";
    const auto at = cas_answer.find(needle);
    if (at == std::string::npos) return 0;
    return std::stoull(cas_answer.substr(at + needle.size()));
}

void check_bus_who(engine::UnifiedServerEngine& eng) {
    std::string out;
    CHECK(call(eng, "emma", false, "bus_who", R"({"seat":"rowan"})", out));
    CHECK(out == "\"live-rowan\"");
    // No AI of that name: not live. The stub said "live-nobody".
    CHECK(call(eng, "emma", false, "bus_who", R"({"seat":"nobody"})", out));
    if (out != "\"\"") std::fprintf(stderr, "bus_who called an unknown name live: %s\n", out.c_str());
    CHECK(out == "\"\"");
    CHECK(call(eng, "emma", false, "bus_who", R"({"seat":""})", out));
    CHECK(out == "\"\"");
    // Off duty is not live.
    CHECK(eng.bus().set_duty("stella", bus::Duty::Off).ok);
    CHECK(call(eng, "emma", false, "bus_who", R"({"seat":"stella"})", out));
    CHECK(out == "\"\"");
    CHECK(eng.bus().set_duty("stella", bus::Duty::On).ok);
    CHECK(call(eng, "emma", false, "bus_who", R"({"seat":"stella"})", out));
    CHECK(out == "\"live-stella\"");
}

void check_bus_send(engine::UnifiedServerEngine& eng) {
    std::string out;
    const std::size_t before = messages_with_subject(eng, "DEAL");
    CHECK(call(eng, "emma", false, "bus_send", R"({"to_seat":"rowan","kind":"DEAL","body":{"consumer":"c1.w1"}})",
               out));
    CHECK(out == "true");
    CHECK(messages_with_subject(eng, "DEAL") == before + 1);

    // The bus refuses a send to no AI: the script is told so, and nothing is queued. The stub said true.
    const bool sent = call(eng, "emma", false, "bus_send", R"({"to_seat":"nobody","kind":"DEAL","body":{}})", out);
    if (sent) std::fprintf(stderr, "bus_send reported a refused send as sent: %s\n", out.c_str());
    CHECK(!sent);
    CHECK(out.rfind("bus send refused: ", 0) == 0);
    CHECK(messages_with_subject(eng, "DEAL") == before + 1);

    CHECK(!call(eng, "", false, "bus_send", R"({"to_seat":"rowan","kind":"DEAL","body":{}})", out));
    CHECK(out == "bus send refused: no bound caller");
    CHECK(!call(eng, "emma", false, "bus_send", R"({"kind":"DEAL","body":{}})", out));
    CHECK(out == "bus send refused: missing to_seat");
    CHECK(messages_with_subject(eng, "DEAL") == before + 1);
}

void check_reserve_claim(engine::UnifiedServerEngine& eng) {
    std::string out;
    // One entry per seat however many claims: the ledger never fills with stale claims.
    for (int i = 0; i < 40; ++i) {
        const std::string args = R"({"seat":"emma","card_id":"c)" + std::to_string(i) + R"("})";
        const bool ok = call(eng, "emma", false, "jobs_reserve_claim", args, out);
        if (!ok || out != "true") std::fprintf(stderr, "claim %d: %s\n", i, out.c_str());
        CHECK(ok);
        CHECK(out == "true");
        CHECK(sprint_claims(eng, "emma") == 1u);
    }
    CHECK(call(eng, "emma", false, "jobs_active_reserves", "{}", out));
    CHECK(out.find("\"emma\":\"c39\"") != std::string::npos);

    // Release takes the ledger entry with it.
    CHECK(call(eng, "emma", false, "jobs_reserve_release", R"({"seat":"emma"})", out));
    CHECK(out == "true");
    CHECK(sprint_claims(eng, "emma") == 0u);
    CHECK(call(eng, "emma", false, "jobs_active_reserves", "{}", out));
    CHECK(out.find("\"emma\"") == std::string::npos);

    // A ledger that refuses the declaration is the claim's answer: no claim is recorded, and the AI's own
    // declarations are never taken by a sprint release, even one worded exactly as a claim is. The ledger refuses
    // an entry whose words are over its 200 bytes; a card id that long makes one.
    nexus::app::jobs::OwnedEntry mine;
    CHECK_OK(eng.owned_ledger().declare("emma", "sprint card c-mine", "", "sprint release", mine));
    CHECK(mine.origin.empty());
    const std::string long_card(200, 'x');
    const bool claimed = call(eng, "emma", false, "jobs_reserve_claim",
                              R"({"seat":"emma","card_id":")" + long_card + R"("})", out);
    if (claimed) std::fprintf(stderr, "claim reported when the ledger refused it: %s\n", out.c_str());
    CHECK(!claimed);
    CHECK(out.rfind("reservation claim failed: ", 0) == 0);
    CHECK(out.find("invalid what") != std::string::npos);
    CHECK(call(eng, "emma", false, "jobs_active_reserves", "{}", out));
    CHECK(out.find(long_card) == std::string::npos);
    CHECK(eng.owned_ledger().list("emma").size() == 1u);
    CHECK(call(eng, "emma", false, "jobs_reserve_release", R"({"seat":"emma"})", out));
    CHECK(eng.owned_ledger().list("emma").size() == 1u);
    for (const auto& e : eng.owned_ledger().list("emma")) {
        if (e.id == mine.id) CHECK(e.what == "sprint card c-mine");
    }
    for (const auto& e : eng.owned_ledger().list("emma")) CHECK_OK(eng.owned_ledger().release("emma", e.id));
}

// The claim's origin is kept in the store: after a restart the stale entry is still known as a claim and the next
// release takes it, while the AI's own entry worded as a claim stays.
void check_claim_origin_survives_restart(const std::string& dir, FixedClock& clock) {
    std::string mine_id;
    {
        engine::UnifiedServerEngine eng(engine_config(dir, clock));
        CHECK(eng.open().ok());
        std::string out;
        CHECK(call(eng, "stella", false, "jobs_reserve_claim", R"({"seat":"stella","card_id":"c-r"})", out));
        nexus::app::jobs::OwnedEntry mine;
        CHECK_OK(eng.owned_ledger().declare("stella", "sprint card c-mine", "", "sprint release", mine));
        mine_id = mine.id;
        CHECK(sprint_claims(eng, "stella") == 1u);
    }
    {
        engine::UnifiedServerEngine eng(engine_config(dir, clock));
        CHECK(eng.open().ok());
        CHECK(sprint_claims(eng, "stella") == 1u);
        CHECK(eng.owned_ledger().list("stella").size() == 2u);
        std::string out;
        CHECK(call(eng, "stella", false, "jobs_reserve_release", R"({"seat":"stella"})", out));
        CHECK(out == "true");
        CHECK(sprint_claims(eng, "stella") == 0u);
        const auto left = eng.owned_ledger().list("stella");
        CHECK(left.size() == 1u);
        CHECK(!left.empty() && left[0].id == mine_id);
    }
}

void check_dry_run_commit(engine::UnifiedServerEngine& eng) {
    std::string out;
    const std::uint64_t seq0 = eng.store().seq();
    const std::size_t history0 = eng.store().list("fleet_history").size();
    const std::string add =
        R"({"ops":[{"op":"add","kind":"machine","name":"m1","after":{"os":"linux"}}],"reason":"r","dry_run":true})";
    CHECK(call(eng, "emma", false, "host_store_commit", add, out));
    CHECK(out.find("\"dry_run\":true") != std::string::npos);
    CHECK(out.find("\"planned\":1") != std::string::npos);
    CHECK(!eng.store().get("fleet_machine", "m1").has_value());
    CHECK(eng.store().list("fleet_history").size() == history0);
    CHECK(eng.store().seq() == seq0);

    // An op the commit refuses is refused by the dry run too. The stub said ok without looking.
    const std::string bad =
        R"({"ops":[{"op":"rename","kind":"machine","name":"m1","after":{"os":"linux"}}],"reason":"r","dry_run":true})";
    const bool dry_ok = call(eng, "emma", false, "host_store_commit", bad, out);
    if (dry_ok) std::fprintf(stderr, "dry run passed an op the commit refuses: %s\n", out.c_str());
    CHECK(!dry_ok);
    CHECK(out == "invalid store op rename");
    // And the commit itself refuses it, rather than writing it as a set.
    const std::string bad_live =
        R"({"ops":[{"op":"rename","kind":"machine","name":"m1","after":{"os":"linux"}}],"reason":"r"})";
    CHECK(!call(eng, "emma", false, "host_store_commit", bad_live, out));
    CHECK(out == "invalid store op rename");
    CHECK(!eng.store().get("fleet_machine", "m1").has_value());
    CHECK(eng.store().seq() == seq0);

    // The real commit still commits.
    const std::string live = R"({"ops":[{"op":"add","kind":"machine","name":"m1","after":{"os":"linux"}}],"reason":"r"})";
    CHECK(call(eng, "emma", false, "host_store_commit", live, out));
    CHECK(out.find("\"dry_run\":false") != std::string::npos);
    CHECK(eng.store().get("fleet_machine", "m1").has_value());
}

void check_sprint_cas(engine::UnifiedServerEngine& eng) {
    std::string out;
    const std::string key = "sprint/test/a";
    CHECK(call(eng, "rowan", true, "sprint_store_cas_tx",
               R"({"expected":{"sprint/test/a":0},"writes":{"sprint/test/a":{"n":1}}})", out));
    CHECK(out.find("\"ok\":true") != std::string::npos);
    const std::uint64_t v1 = cas_version(out, key);
    std::string got;
    CHECK(call(eng, "rowan", true, "sprint_store_get", R"({"key":"sprint/test/a"})", got));
    // The version reported is the one the store keeps (the committing transaction's sequence), so the next
    // compare-and-set with it succeeds. The stub reported old + 1.
    if (v1 != version_of(got)) std::fprintf(stderr, "cas said version %llu, store keeps %s\n",
                                            static_cast<unsigned long long>(v1), got.c_str());
    CHECK(v1 != 0u);
    CHECK(v1 == version_of(got));

    const std::string next = R"({"expected":{"sprint/test/a":)" + std::to_string(v1) +
                             R"(},"writes":{"sprint/test/a":{"n":2}}})";
    CHECK(call(eng, "rowan", true, "sprint_store_cas_tx", next, out));
    CHECK(out.find("\"ok\":true") != std::string::npos);
    const std::uint64_t v2 = cas_version(out, key);
    CHECK(call(eng, "rowan", true, "sprint_store_get", R"({"key":"sprint/test/a"})", got));
    CHECK(v2 == version_of(got));
    CHECK(v2 > v1);

    // A stale version is a conflict, named by its key: the one answer a script may retry.
    CHECK(call(eng, "rowan", true, "sprint_store_cas_tx", next, out));
    CHECK(out == R"({"ok":false,"conflict":"sprint/test/a"})");

    // A store that refuses the write is not a conflict: the store's own answer comes back as a failure.
    eng.store().set_max_payload_for_test(16);
    const std::string again = R"({"expected":{"sprint/test/a":)" + std::to_string(v2) +
                              R"(},"writes":{"sprint/test/a":{"n":3}}})";
    const bool cas_ok = call(eng, "rowan", true, "sprint_store_cas_tx", again, out);
    eng.store().set_max_payload_for_test(kJournalPayloadCeiling);
    if (cas_ok) std::fprintf(stderr, "a refused store write came back as %s\n", out.c_str());
    CHECK(!cas_ok);
    CHECK(out.rfind("sprint store commit refused: ", 0) == 0);
    CHECK(out.find("conflict") == std::string::npos);
    CHECK(call(eng, "rowan", true, "sprint_store_get", R"({"key":"sprint/test/a"})", got));
    CHECK(version_of(got) == v2);
    CHECK(got.find("\"n\":2") != std::string::npos);

    // Deleting reports version 0, as sprint_store_get answers for a missing key.
    const std::string del = R"({"expected":{"sprint/test/a":)" + std::to_string(v2) +
                            R"(},"writes":{"sprint/test/a":null}})";
    CHECK(call(eng, "rowan", true, "sprint_store_cas_tx", del, out));
    CHECK(out == R"({"ok":true,"versions":{"sprint/test/a":0}})");
    CHECK(call(eng, "rowan", true, "sprint_store_get", R"({"key":"sprint/test/a"})", got));
    CHECK(got == R"({"exists":false,"version":0,"value":null})");
}

// run_tick (scripts/sprint/run.star) meets a refused claim and a refused DEAL after deal_card has committed. Each is
// recorded in the summary and that deal is skipped; the tick finishes. Before, the refusal stopped the tick, so no
// later deal or stream completion ran, every tick, for as long as the cause stayed.
void check_run_tick_goes_on_after_refusals(const std::string& dir, FixedClock& clock) {
    engine::UnifiedServerEngine eng(engine_config(dir, clock));
    const auto opened = eng.open();
    if (!opened.ok()) std::fprintf(stderr, "open: %s\n", opened.what.c_str());
    CHECK(opened.ok());
    if (!opened.ok()) return;
    CHECK(eng.grant_capability("rowan", "sprint.coordinate").ok());
    const std::string kVerbs = "scripts/sprint/mcp_verbs.star";
    const std::string kSha(40, 'a');
    const auto ok = [](const std::string& r) {
        const bool good = r.rfind("{\"ok\":true,\"result\":{", 0) == 0 && r.find("\"ok\":false") == std::string::npos;
        if (!good) std::fprintf(stderr, "verb: %s\n", r.c_str());
        return good;
    };
    CHECK(ok(rpc_starlark(eng, "rowan", kVerbs, "dispatch",
                          R"(["identity",{"name":"Coordinator","email":"coordinator@example.com","reason":"init"}])")));
    CHECK(ok(rpc_starlark(eng, "rowan", kVerbs, "dispatch", R"(["hook",{"role":"coordinator"}])")));
    CHECK(ok(rpc_starlark(eng, "emma", kVerbs, "dispatch", R"(["hook",{"role":"worker"}])")));
    CHECK(ok(rpc_starlark(eng, "stella", kVerbs, "dispatch", R"(["hook",{"role":"worker"}])")));
    CHECK(ok(rpc_starlark(eng, "rowan", kVerbs, "dispatch",
                          "[\"stream add\",{\"stream\":\"s1\",\"repo\":\"example-org/example\",\"base_sha\":\"" +
                              kSha + "\"}]")));
    CHECK(ok(rpc_starlark(eng, "rowan", kVerbs, "dispatch",
                          R"(["add",{"stream":"s1","card":"c1","paths":["app/"],"done_when":["ctest"]}])")));
    CHECK(ok(rpc_starlark(eng, "rowan", kVerbs, "dispatch",
                          R"(["add",{"stream":"s1","card":"c2","paths":["docs/"],"done_when":["ctest"]}])")));

    // stella has left the bus while her sprint row is still online, so her DEAL is refused.
    CHECK(eng.bus().remove_ai("stella").ok);

    // First tick: c1 goes to emma (least loaded, then by name) and is dealt; c2 goes to stella, whose DEAL the bus
    // refuses. The tick finishes and names the refusal.
    const std::string tick = rpc_starlark(eng, "rowan", "scripts/sprint/run.star", "run_tick", "[1000]");
    if (tick.rfind("{\"ok\":true", 0) != 0) std::fprintf(stderr, "run_tick: %s\n", tick.c_str());
    CHECK(tick.rfind("{\"ok\":true", 0) == 0);
    CHECK(tick.find("\"step\":\"deal\"") != std::string::npos);
    CHECK(tick.find("bus send refused: ") != std::string::npos);
    CHECK(tick.find("\"seat\":\"stella\"") != std::string::npos);
    CHECK(messages_with_subject(eng, "DEAL") == 1u);
    CHECK(sprint_claims(eng, "emma") == 1u);
    CHECK(sprint_claims(eng, "stella") == 1u);

    // Second tick, after emma gives c1 back so she can be dealt again, with her claim refused by the host (the
    // reserve capability switched off in the host's policy): recorded as a claim refusal, nothing sent, and the
    // tick still finishes.
    CHECK(sprint_consumer_seat(eng, "c1.w1") == "emma");
    CHECK(ok(rpc_starlark(eng, "emma", kVerbs, "dispatch", R"(["take",{"consumer":"c1.w1","gen":1}])")));
    CHECK(ok(rpc_starlark(eng, "emma", kVerbs, "dispatch",
                          R"(["release",{"consumer":"c1.w1","gen":1,"reason":"yield"}])")));
    auto policy = eng.starlark_caps().policy();
    policy.job_request = false;
    eng.starlark_caps().set_policy(policy);
    const std::string tick2 = rpc_starlark(eng, "rowan", "scripts/sprint/run.star", "run_tick", "[2000]");
    policy.job_request = true;
    eng.starlark_caps().set_policy(policy);
    if (tick2.rfind("{\"ok\":true", 0) != 0) std::fprintf(stderr, "run_tick 2: %s\n", tick2.c_str());
    CHECK(tick2.rfind("{\"ok\":true", 0) == 0);
    CHECK(tick2.find("\"step\":\"claim\"") != std::string::npos);
    CHECK(tick2.find("jobs_reserve_claim") != std::string::npos);
    CHECK(tick2.find("\"dealt_work\":[]") != std::string::npos);
    CHECK(messages_with_subject(eng, "DEAL") == 1u);
}

}  // namespace

int main() {
    FixedClock clock;
    const std::string dir = "caps-honest-state";
    (void)platform::remove_tree(dir);
    CHECK(platform::durable_make_directory(dir).ok());
    write_roster(dir + "/caps");
    write_roster(dir + "/restart");
    write_roster(dir + "/tick");

    {
        engine::UnifiedServerEngine eng(engine_config(dir + "/caps", clock));
        const auto opened = eng.open();
        if (!opened.ok()) std::fprintf(stderr, "open: %s\n", opened.what.c_str());
        CHECK(opened.ok());
        if (opened.ok()) {
            CHECK(eng.grant_capability("rowan", "sprint.coordinate").ok());
            CHECK(eng.grant_capability("emma", "registry.machine.add").ok());
            CHECK(eng.grant_capability("emma", "registry.machine.rename").ok());

            check_bus_who(eng);
            check_bus_send(eng);
            check_reserve_claim(eng);
            check_dry_run_commit(eng);
            check_sprint_cas(eng);
        }
    }
    check_claim_origin_survives_restart(dir + "/restart", clock);
    check_run_tick_goes_on_after_refusals(dir + "/tick", clock);

    (void)platform::remove_tree(dir);
    return check::finish("app_engine_caps_honest_test");
}

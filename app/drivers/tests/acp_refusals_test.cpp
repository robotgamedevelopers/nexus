// What Grok and Antigravity say when the account is out of its usage, throttled or not verified, and what is only a
// failed turn, through the real session manager. Each states v1.0.80's behaviour (drivers/rpc/nexus_rpc/backends.py and
// driver.py, the lines beside each). Traffic: v1's own fixtures, or the words v1 quotes from a transcript.
#include "agy_reply.h"
#include "grok_rig.h"
#include "provider_refusal.h"

#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <sstream>
#include <utility>

#if !defined(_WIN32)
#include <fcntl.h>
#include <unistd.h>
#endif

namespace {

using namespace nexus::app::drivers;
using namespace nexus::app::drivers::grok_rig;
namespace store = nexus::app::store;

#define CHECK(x)                                                               \
    do {                                                                       \
        if (!(x)) {                                                            \
            std::fprintf(stderr, "CHECK FAILED at line %d: %s\n", __LINE__, #x); \
            std::exit(1);                                                      \
        }                                                                      \
    } while (0)

constexpr const char* kEnd = R"({"stopReason":"end_turn"})";
const std::string kQuota =
    "\xe2\x9a\xa0 Individual quota reached. Please upgrade your subscription to increase your limits. Resets in 1h29m53s.";

JsonValue fixture(const char* name) {
    std::ifstream f(std::string(NEXUS_RPC_FIXTURES) + "/" + name);
    std::stringstream all;
    all << f.rdbuf();
    JsonValue doc;
    CHECK(parse_json(all.str(), doc, 4u << 20).is_ok());
    return doc;
}

std::string replaced(std::string in, const std::string& from, const std::string& to) {
    for (std::size_t at = in.find(from); at != std::string::npos; at = in.find(from, at + to.size()))
        in.replace(at, from.size(), to);
    return in;
}

std::string billing(double used, bool on_demand = false) {
    return R"({"on_demand_enabled":)" + std::string(on_demand ? "true" : "false") +
           R"(,"subscription_tier":"SuperGrok","config":{"creditUsagePercent":)" + std::to_string(used) +
           R"(,"currentPeriod":{"start":"2026-12-01T00:00:00Z","end":"2026-12-08T00:00:00Z"}}})";
}
constexpr std::uint64_t kPeriodEnd = 1796688000;  // 2026-12-08T00:00:00Z

// fixtures/throttle.json: a rate limit or an overload, however it is told (turn_throttle 143-166, grok_completion_limit
// 117-122, executor_failure 2499-2511).
void every_recorded_throttle_is_a_rate_limit() {
    int seen = 0;
    const JsonValue cases = fixture("throttle.json");
    for (const auto& c : *cases.as_array()) {
        const auto harness = c.get_str("harness").value_or("");
        if (harness != "grok" && harness != "antigravity") continue;
        ++seen;
        Rig r(harness == "grok" ? Harness::Grok : Harness::Antigravity);
        CHECK(r.ok && r.submit("work"));
        const JsonValue& scenario = *c.get("scenario");
        if (const JsonValue* events = scenario.get("events")) {
            for (const auto& e : *events->as_array()) CHECK(r.say(replaced(e.dump(), "provider-session", kSid)));
        }
        const JsonValue& response = *scenario.get("response");
        if (r.snap().open_turn != 0) {
            CHECK(response.get("error") ? r.refuse(response.get("error")->dump()) : r.answer(response.get("result")->dump()));
        }
        if (r.snap().open_turn != 0 || r.snap().last_error_code != "rate-limit") {
            std::fprintf(stderr, "case %s: %s\n", c.get_str("name").value_or("?").c_str(), r.snap().last_error_code.c_str());
            CHECK(false);
        }
        CHECK(!r.snap().credits.out() && r.ai_text().empty());
    }
    CHECK(seen == 10);
    std::printf("  PASS every_recorded_throttle_is_a_rate_limit\n");
}

// quota_notice 257-274: the notice, whole and however cut into chunks, is the turn's usage limit, with its reset time,
// and is never the AI's words. Nothing goes to the empty account until then; then the work goes on.
void antigravity_out_of_quota_holds_the_account() {
    for (const std::size_t cut : {std::size_t{0}, std::size_t{3}, std::size_t{20}, kQuota.size() - 4}) {
        Rig r(Harness::Antigravity);
        CHECK(r.ok && r.submit("work") && r.submit("and this after"));
        if (cut) CHECK(r.say(text(kSid, kQuota.substr(0, cut))));
        CHECK(r.say(text(kSid, kQuota.substr(cut))));
        if (r.snap().open_turn != 0) CHECK(r.answer(kEnd));
        CHECK(r.ai_text().empty());
        CHECK(r.snap().last_error_code == "usage-limit" && r.snap().credits.out());
        const std::uint64_t at = r.snap().credits.reset_at();
        CHECK(at == r.now / 1000 + 5393 || at == r.now / 1000 + 5392);
        for (int i = 0; i < 3; ++i) CHECK(r.poll());
        CHECK(r.snap().open_turn == 0 && r.wrote("and this after") == 0 && r.snap().queue.size() == 1);
        // At the reset a fresh process loads the conversation and what the limit cut goes on.
        r.now = at * 1000 + 5;
        (void)r.mgr->check_reset_auto_wakes(r.now);
        for (int i = 0; i < 3; ++i) CHECK(r.poll());
        CHECK(r.wrote("session/load") == 1 && r.snap().open_turn != 0);
    }
    std::printf("  PASS antigravity_out_of_quota_holds_the_account\n");
}

// Reply text is the model's to write: a phrase of the notice, or the notice with words around it, is only words.
void the_ais_own_words_are_never_a_notice() {
    for (const std::string& said :
         {std::string("Individual quota reached."), kQuota + " So I stopped.",
          std::string("Your answer is 4."), std::string("Verification Required is what the page shows."),
          std::string("agent smith"), std::string("\xe2\x9a\xa0 Careful with that file.")}) {
        for (std::size_t step : {std::size_t{1}, std::size_t{7}, said.size()}) {
            AgyReply reply;
            std::string shown;
            const auto take = [&](AgyReply::Said s) {
                CHECK(!s.error);
                shown += s.text;
            };
            for (std::size_t i = 0; i < said.size();) {
                std::size_t end = std::min(said.size(), i + step);
                while (end < said.size() && (static_cast<unsigned char>(said[end]) & 0xc0) == 0x80) ++end;
                take(reply.chunk(said.substr(i, end - i), 1, 1000));
                i = end;
            }
            take(reply.release(1, 1000));
            CHECK(shown == said);
        }
    }
    // Quoted after words of its own; agy's notice can also follow them, in a chunk of its own, when the usage runs out.
    AgyReply quotes;
    CHECK(quotes.chunk("It said: " + kQuota, 1, 1000).text == "It said: " + kQuota);
    CHECK(quotes.chunk(" Then", 1, 1000).text == " Then");
    const auto out = quotes.chunk(kQuota.substr(0, 40), 1, 1000);
    CHECK(out.text.empty() && !out.error);
    CHECK(quotes.chunk(kQuota.substr(40), 1, 1000).text.empty());
    const auto end = quotes.release(1, 1000);
    CHECK(end.error && end.error->code == proto::ErrorCode::UsageLimit && end.error->resets_at == 5394u);
    std::printf("  PASS the_ais_own_words_are_never_a_notice\n");
}

// verification_notice 277-289, account_verification 312-321, tell_verification 355-370; the recorded reply and 403.
void an_unverified_account_shows_the_link() {
    const JsonValue f = fixture("antigravity-validation-required.json");
    {
        Rig r(Harness::Antigravity);
        CHECK(r.ok && r.submit("work"));
        for (const auto& c : *f.get("acp_reply_chunks")->as_array()) CHECK(r.say(text(kSid, *c.as_string())));
        CHECK(r.answer(f.get("acp_prompt_result")->dump()));
        CHECK(r.snap().open_turn == 0 && r.snap().last_error_code == "account-verification");
        CHECK(!r.snap().credits.out() && !r.snap().sign_in_held);
        CHECK(r.ai_text().find("https://accounts.google.com") != std::string::npos);
    }
    {
        Rig r(Harness::Antigravity);
        CHECK(r.ok && r.submit("work"));
        CHECK(r.refuse(R"({"code":-32603,"message":"Internal error","data":)" + f.get("cloud_code_403")->dump() + "}"));
        CHECK(r.snap().last_error_code == "account-verification");
        CHECK(r.ai_text().find("[Verify your account](https://accounts.google.com/v3/signin/continue?plt=REDACTED") !=
              std::string::npos);
        CHECK(r.ai_text().find("[Learn more](https://support.google.com/accounts?p=al_alert)") != std::string::npos);
        // The link is a sign-in: it is in the tab alone.
        CHECK(r.snap().last_error_message.find("https://") == std::string::npos);
    }
    CHECK(agy_verification_text(nullptr, "Go to https://evil.example/google.com now").find("evil") == std::string::npos);
    CHECK(agy_verification_text(nullptr, "Go to https://accounts.google.com.evil.example/x").find("evil") == std::string::npos);
    std::printf("  PASS an_unverified_account_shows_the_link\n");
}

// turn_quota 169-193, antigravity_throttle 128-140: one model's quota leaves the account usable.
void one_models_quota_is_only_a_failed_turn() {
    for (const char* words : {"RESOURCE_EXHAUSTED: You have exhausted your quota on this model.",
                              "RESOURCE_EXHAUSTED (QUOTA_EXHAUSTED)", "the tool spent its credits"}) {
        Rig r(Harness::Antigravity);
        CHECK(r.ok && r.submit("work"));
        CHECK(r.refuse(R"({"code":-32000,"message":")" + std::string(words) + R"("})"));
        CHECK(r.snap().last_error_code == "driver_turn_failed" && !r.snap().credits.out() && !r.snap().wake_pending);
        CHECK(r.snap().last_error_message.find(words) != std::string::npos);
        // The refused turn ends its process (take_agy_said): the next prompt waits for the fresh one to load.
        for (int i = 0; i < 4; ++i) CHECK(r.poll());
        CHECK(r.submit("another model"));
        for (int i = 0; i < 6 && r.snap().open_turn == 0; ++i) CHECK(r.poll());
        CHECK(r.snap().open_turn != 0);
    }
    std::printf("  PASS one_models_quota_is_only_a_failed_turn\n");
}

// EXECUTOR_ERROR 2476-2527: agy says it as the reply and keeps the prompt open.
void an_executor_error_ends_the_turn_and_the_process() {
    Rig r(Harness::Antigravity);
    CHECK(r.ok && r.submit("work") && r.submit("next"));
    const std::uint64_t turn = r.snap().open_turn;
    CHECK(r.say(text(kSid, "agent executor error: building toolbox: tool \\\"mcp_nexus_project_nexus_spr")));
    CHECK(r.snap().open_turn == turn);
    CHECK(r.say(text(kSid, "int\\\" advertises an invalid parameter schema: no regex")));
    CHECK(r.ai_text().empty() && r.snap().last_error_code != "usage-limit");
    bool told = false;
    for (const auto& t : r.snap().transcript)
        told = told || t.text.find("it refused the nexus tool nexus_sprint, whose parameter schema is invalid") != std::string::npos;
    CHECK(told);
    r.prompts.clear();  // the old process has the first prompt still
    for (int i = 0; i < 4; ++i) CHECK(r.poll());
    CHECK(r.wrote("session/load") == 1 && r.prompts.size() == 1 && r.snap().open_turn == turn + 1);
    CHECK(r.say(text(kSid, "Done.")) && r.answer(kEnd) && r.ai_text().find("Done.") != std::string::npos);
    std::printf("  PASS an_executor_error_ends_the_turn_and_the_process\n");
}

// grok_refused (driver.py 1391-1412), grok_quota (backends.py 672-695).
void groks_internal_error_is_out_of_credits_when_the_billing_says_so() {
    constexpr const char* kInternal = R"({"code":-32603,"message":"Internal error"})";
    {
        Rig r(Harness::Grok, billing(40));
        CHECK(r.ok && r.submit("work") && r.submit("and this after"));
        CHECK(r.wrote("_x.ai/billing") == 1);
        CHECK(r.snap().meter && r.snap().meter->quota.size() == 1 && r.snap().meter->quota[0].minutes == 10080 &&
              r.snap().meter->quota[0].used_percent == 40.0);
        r.billing = billing(100);
        CHECK(r.refuse(kInternal) && r.poll());
        CHECK(r.wrote("_x.ai/billing") == 2);
        CHECK(r.snap().open_turn == 0 && r.snap().last_error_code == "usage-limit");
        CHECK(r.snap().credits.out() && r.snap().credits.reset_at() == kPeriodEnd);
        CHECK(r.wrote("and this after") == 0 && r.snap().queue.size() == 1);
        // While that stands the billing is not asked again (Glenn: "once").
        CHECK(r.submit("the person tries") && r.refuse(kInternal) && r.snap().last_error_code == "usage-limit");
        CHECK(r.wrote("_x.ai/billing") == 2);
    }
    for (const std::string& says : {billing(40), billing(100, true), std::string(R"({"subscription_tier":"SuperGrok"})")}) {
        Rig r(Harness::Grok, says);
        CHECK(r.ok && r.submit("work") && r.refuse(kInternal) && r.poll());
        CHECK(r.snap().open_turn == 0 && r.snap().last_error_code == "driver_turn_failed" && !r.snap().credits.out());
        CHECK(r.snap().last_error_message == "Internal error");
        const std::size_t asked = r.wrote("_x.ai/billing");
        CHECK(r.submit("again") && r.refuse(kInternal) && r.poll() && r.wrote("_x.ai/billing") == asked + 1);
    }
    {
        Rig r;  // no answer: told as it was, five seconds later
        CHECK(r.ok && r.submit("work") && r.refuse(kInternal) && r.poll());
        CHECK(r.snap().open_turn != 0);
        r.now += HarnessAdapter::kGrokBillingWaitMs;
        CHECK(r.poll() && r.snap().open_turn == 0 && r.snap().last_error_message == "Internal error");
    }
    std::printf("  PASS groks_internal_error_is_out_of_credits_when_the_billing_says_so\n");
}

// grok_completion_limit 117-122: a refusal inside a "cancelled" result or the completion notice.
void a_grok_limit_inside_a_cancelled_answer_is_a_limit() {
    for (const bool in_result : {true, false}) {
        Rig r(Harness::Grok, billing(100));
        CHECK(r.ok && r.submit("work"));
        if (!in_result) {
            CHECK(r.say(notification("_x.ai/session/prompt_complete",
                                     R"({"sessionId":"grok-session","promptId":"mine","errorKind":"usage_limit_reached"})")));
        }
        CHECK(r.answer(in_result ? R"({"stopReason":"cancelled","_meta":{"errorKind":"usage_limit_reached"}})"
                                 : R"({"stopReason":"cancelled"})"));
        CHECK(r.poll() && r.snap().last_error_code == "usage-limit" && r.snap().credits.reset_at() == kPeriodEnd);
    }
    Rig r;
    CHECK(r.ok && r.submit("work") && r.answer(R"({"stopReason":"cancelled"})"));
    CHECK(r.snap().last_error_code.empty() && r.snap().open_turn == 0);
    std::printf("  PASS a_grok_limit_inside_a_cancelled_answer_is_a_limit\n");
}

// reset_in 86-95.
void the_wait_words_give_a_time() {
    CHECK(reset_in("Resets in 1h29m53s.", 1000) == 5394u);
    CHECK(reset_in("it resets in 2 d 3 h", 0) == 2u * 86400 + 3 * 3600);
    CHECK(reset_in("RESET IN 5m", 0) == 300u);
    for (const char* none : {"resets in 3 hours", "resets in soon", "presets in 5m", "resets in 40d", "resets in 0s",
                             "resets in 123456s", "resets at 5m"}) {
        CHECK(!reset_in(none, 0));
    }
    std::printf("  PASS the_wait_words_give_a_time\n");
}

} // namespace

// Ported from rowan/v2-drivers-acp without groks_own_turn_can_be_refused_too: that case needs Grok's own turns
// (rowan/v2-tools-whole), which this branch does not take.

// The rest of a refusal that waits, and what a cold reader found around it.
constexpr const char* kInternalError = R"({"code":-32603,"message":"Internal error"})";

void a_refusal_that_waits_ends_its_turn_once() {
    {
        // A message given while it waits is not written into the prompt that is over: it is the next one.
        Rig r;
        CHECK(r.ok && r.submit("work") && r.refuse(kInternalError));
        CHECK(r.mgr->steer_open_turn("s", "and this", true, nullptr, r.now).is_ok() && r.poll());
        CHECK(r.wrote("_x.ai/interject") == 0 && r.snap().open_turn != 0);
        r.now += HarnessAdapter::kGrokBillingWaitMs;
        CHECK(r.poll() && r.poll() && r.snap().last_error_code != "driver_exit");
        CHECK(r.prompts.size() == 1 && r.wrote("and this") == 1);
    }
    for (const bool typed : {false, true}) {
        // Grok ends by itself meanwhile: the refusal is told, never a crash, and a limit still holds the account.
        Rig r;
        CHECK(r.ok && r.submit("work"));
        CHECK(typed ? r.answer(R"({"stopReason":"cancelled","_meta":{"errorKind":"usage_limit_reached"}})")
                    : r.refuse(kInternalError));
        r.host.exit_all(1);
        for (int i = 0; i < 4; ++i) CHECK(r.poll());
        CHECK(r.snap().last_error_code == (typed ? "usage-limit" : "driver_turn_failed"));
        // A limit with no reset holds the queue for a new prompt without marking the driver down; only a usage
        // limit marks the account out.
        CHECK(r.snap().return_owed == 0 && !r.snap().driver_down && r.snap().credits.out() == typed);
    }
    {
        Rig r;  // the person stops: that is how the turn ended
        CHECK(r.ok && r.submit("work") && r.refuse(kInternalError) && r.mgr->blank_slate("s").is_ok() && r.poll());
        CHECK(r.snap().open_turn == 0 && r.snap().last_error_code.empty());
    }
    {
        // Its completion told the limit; the answer is then only "Internal error".
        Rig r;
        CHECK(r.ok && r.submit("work"));
        CHECK(r.say(notification("_x.ai/session/prompt_complete",
                                 R"({"sessionId":"grok-session","promptId":"mine","errorKind":"rate_limited"})")));
        CHECK(r.refuse(kInternalError) && r.snap().last_error_code == "rate-limit");
    }
    std::printf("  PASS a_refusal_that_waits_ends_its_turn_once\n");
}

// A limit with no reset time still holds the queue: nothing waiting is spent as its own check, neither by
// the refusal's own drain, nor by later polls past the recovery backoff, nor by the process ending, nor by a
// server restart. The person's next prompt is the check and opens directly; a change of account lifts the hold
// (limits_credits_test.cpp account_switch_lifts_hold).
// A server restart over the same store: the manager is gone, the record is kept, and a new manager reads it.
void restart_rig(Rig& r) {
    r.store->abandon_lock_for_test();
    r.mgr.reset();
    r.store.reset();
    r.mem.clean_reboot();
    CHECK(store::Store::open(r.mem, "grok-rig", store::OpenOptions{}, r.store).is_ok());
    CHECK(DriverSessionManager::open(*r.store, r.host, "srv1", "/srv", r.mgr).is_ok());
    r.mgr->set_wall_wrapper([](const SessionConfig&, const HarnessLaunchOptions&, std::vector<std::string>& argv,
                               std::vector<int>&) {
        argv.insert(argv.begin(), {"/test/wall-exec", "--"});
        return Status::ok();
    });
    r.mgr->set_admin_authority([](const std::string&) { return true; });
}

void no_reset_limit_holds_the_queue() {
    constexpr const char* kBareInternal = R"({"code":-32603,"message":"Internal error"})";
    {
        // Antigravity's balance notice names no wait.
        Rig r(Harness::Antigravity);
        CHECK(r.ok && r.submit("work") && r.submit("and this after"));
        CHECK(r.say(text(kSid, "\xe2\x9a\xa0 Your AI credits balance is too low to continue.")));
        if (r.snap().open_turn != 0) CHECK(r.answer(kEnd));
        CHECK(r.snap().last_error_code == "usage-limit" && r.snap().credits.out());
        CHECK(!r.snap().credits.reset_at() && !r.snap().wake_pending && !r.snap().driver_down);
        for (int i = 0; i < 3; ++i) CHECK(r.poll());
        CHECK(r.snap().open_turn == 0 && r.snap().queue.size() == 1 && r.wrote("and this after") == 0);
        // Past the first recovery backoff the queue still waits: no recovery runs, and the shown error stands.
        for (int i = 0; i < 600; ++i) CHECK(r.poll());
        CHECK(r.snap().open_turn == 0 && r.snap().queue.size() == 1 && r.wrote("and this after") == 0);
        CHECK(r.snap().last_error_code == "usage-limit" && !r.snap().driver_down);
        // The process nexus ended for the spent host owes nothing at its exit: no down, no driver_exit, no
        // recovery, and the error stands.
        r.host.exit_all(1);
        for (int i = 0; i < 6; ++i) CHECK(r.poll());
        CHECK(r.snap().open_turn == 0 && r.snap().queue.size() == 1 && r.wrote("and this after") == 0);
        CHECK(r.snap().last_error_code == "usage-limit" && !r.snap().driver_down);
        // A server restart opens the same hole: what waited still waits for a new prompt.
        restart_rig(r);
        for (int i = 0; i < 10; ++i) CHECK(r.poll());
        CHECK(r.snap().open_turn == 0 && r.snap().queue.size() == 1 && r.wrote("and this after") == 0);
        CHECK(r.snap().credits.out() && !r.snap().credits.reset_at() && !r.snap().driver_down);
        CHECK(r.snap().last_error_code == "usage-limit");
        // The person's next prompt is the check: what waited goes first on the fresh driver.
        CHECK(r.submit("the person tries"));
        CHECK(r.snap().open_turn != 0 && r.wrote("and this after") == 1);
    }
    {
        // Grok's typed limit whose billing answer is missing names none either.
        Rig r;
        CHECK(r.ok && r.submit("work") && r.submit("queued behind"));
        CHECK(r.say(notification("_x.ai/session/prompt_complete",
                                 R"({"sessionId":"grok-session","promptId":"mine","errorKind":"usage_limit_reached"})")));
        CHECK(r.refuse(kBareInternal) && r.poll());
        CHECK(r.wrote("_x.ai/billing") == 2);
        r.now += HarnessAdapter::kGrokBillingWaitMs;
        CHECK(r.poll() && r.poll());
        CHECK(r.snap().open_turn == 0 && r.snap().last_error_code == "usage-limit" && r.snap().credits.out());
        CHECK(!r.snap().credits.reset_at() && !r.snap().wake_pending && !r.snap().driver_down);
        CHECK(r.snap().queue.size() == 1 && r.wrote("queued behind") == 0);
        for (int i = 0; i < 3; ++i) CHECK(r.poll());
        CHECK(r.snap().open_turn == 0 && r.snap().queue.size() == 1 && r.wrote("queued behind") == 0);
        // Past the first recovery backoff, and past a server restart, the queue still waits for a new prompt.
        for (int i = 0; i < 600; ++i) CHECK(r.poll());
        CHECK(r.snap().open_turn == 0 && r.snap().queue.size() == 1 && r.wrote("queued behind") == 0);
        CHECK(r.snap().last_error_code == "usage-limit" && !r.snap().driver_down);
        restart_rig(r);
        for (int i = 0; i < 10; ++i) CHECK(r.poll());
        CHECK(r.snap().open_turn == 0 && r.snap().queue.size() == 1 && r.wrote("queued behind") == 0);
        CHECK(r.snap().credits.out() && !r.snap().credits.reset_at() && !r.snap().driver_down);
        CHECK(r.submit("the person tries"));
        CHECK(r.snap().open_turn != 0 && r.wrote("queued behind") == 1);
    }
    std::printf("  PASS no_reset_limit_holds_the_queue\n");
}

// The same wait with nothing queued: a person's prompt that arrives with no driver, while out with no reset
// ahead, is the check. It is queued while the fresh driver starts and sent once it is up, with no second prompt
// needed to get it through.
void no_reset_empty_queue_new_prompt_opens() {
    Rig r(Harness::Antigravity);
    CHECK(r.ok && r.submit("work"));
    CHECK(r.say(text(kSid, "\xe2\x9a\xa0 Your AI credits balance is too low to continue.")));
    if (r.snap().open_turn != 0) CHECK(r.answer(kEnd));
    CHECK(r.snap().last_error_code == "usage-limit" && r.snap().credits.out());
    CHECK(!r.snap().credits.reset_at() && !r.snap().wake_pending && !r.snap().driver_down);
    CHECK(r.snap().queue.empty());
    // The process nexus ended for the spent host exits: nothing is owed, and nothing waits.
    r.host.exit_all(1);
    for (int i = 0; i < 6; ++i) CHECK(r.poll());
    CHECK(r.snap().open_turn == 0 && r.snap().queue.empty() && !r.snap().driver_down);
    CHECK(r.snap().last_error_code == "usage-limit");
    // The person's next prompt is the check: it opens on the fresh driver without a second prompt.
    CHECK(r.submit("the person tries"));
    CHECK(r.snap().open_turn != 0 && r.wrote("the person tries") == 1);
    std::printf("  PASS no_reset_empty_queue_new_prompt_opens\n");
}

// A failed start leaves the retry to the recovery: the new prompt's pass lifts recovery_can_run, so the prompt
// opens once the recovery's wait passes, with no second prompt needed to get it through.
void no_reset_failed_start_keeps_the_pass() {
    Rig r(Harness::Antigravity);
    CHECK(r.ok && r.submit("work") && r.submit("and this after"));
    CHECK(r.say(text(kSid, "\xe2\x9a\xa0 Your AI credits balance is too low to continue.")));
    if (r.snap().open_turn != 0) CHECK(r.answer(kEnd));
    CHECK(r.snap().last_error_code == "usage-limit" && r.snap().credits.out());
    CHECK(!r.snap().credits.reset_at() && !r.snap().wake_pending && !r.snap().driver_down);
    CHECK(r.snap().queue.size() == 1);
    // The fresh driver's open fails once: one failed start, owed to the recovery.
    bool fail_open_once = true;
    r.host.set_reply_handler([&](std::string_view line) {
        r.written.emplace_back(line);
        JsonValue v;
        std::vector<std::string> out;
        if (!parse_json(line, v).is_ok() || !v.get("id")) return out;
        const std::string id = v.get("id")->dump();
        const std::string method = v.get_str("method").value_or("");
        if (method == "session/prompt") r.prompts.push_back(id);
        else if (method == "session/new" || method == "session/load") {
            if (fail_open_once) {
                fail_open_once = false;
                out.push_back(R"({"jsonrpc":"2.0","id":)" + id +
                              R"json(,"error":{"code":-32603,"message":"Agent RPC failure: open refused (try again)"}})json");
            } else if (method == "session/new") {
                out.push_back(R"({"jsonrpc":"2.0","id":)" + id + R"(,"result":{"sessionId":")" + kSid + R"("}})");
            } else {
                out.push_back(R"({"jsonrpc":"2.0","id":)" + id + R"(,"result":{}})");
            }
        } else if (method == "_x.ai/billing") {
            if (id.find("nexus-billing-") != std::string::npos) {
                if (!r.billing.empty())
                    out.push_back(R"({"jsonrpc":"2.0","id":)" + id + R"(,"result":)" + r.billing + "}");
            } else if (!r.billing.empty()) {
                out.push_back(R"({"jsonrpc":"2.0","id":)" + id + R"(,"result":)" + r.billing + "}");
            } else {
                out.push_back(R"({"jsonrpc":"2.0","id":)" + id +
                              R"(,"result":{"subscription_tier":"SuperGrok"}})");
            }
        } else if (method == "initialize") {
            out.push_back(R"({"jsonrpc":"2.0","id":)" + id + R"(,"result":{}})");
        }
        return out;
    });
    CHECK(r.mgr->submit_prompt("s", "the person tries", nullptr, false, r.now += 10).is_ok());
    (void)r.mgr->poll_session("s", 0, r.now += 10);  // the boot fails: one failed start
    (void)r.mgr->poll_session("s", 0, r.now += 10);
    CHECK(!fail_open_once);
    CHECK(r.snap().open_turn == 0 && r.snap().queue.size() == 2);
    CHECK(r.snap().failed_starts == 1 && r.snap().driver_down);
    CHECK(r.snap().last_error_code == "harness");
    // Past the first recovery backoff the owed retry runs for the pass: the prompt opens, no second prompt needed.
    for (int i = 0; i < 600; ++i) CHECK(r.poll());
    CHECK(r.snap().open_turn != 0 && r.wrote("and this after") == 1 && r.snap().queue.size() == 1);
    std::printf("  PASS no_reset_failed_start_keeps_the_pass\n");
}

// The stop discards the pass with its prompt: a person's prompt queued while the driver was closing carries the
// pass, the stop drops it and keeps the peer's, and a sibling's later lift must not spend it on what stayed.
void stop_discards_the_no_reset_pass() {
    Rig r(Harness::Antigravity);
    CHECK(r.ok && r.submit("work"));
    CHECK(r.mgr->submit_prompt("s", "old peer", nullptr, true, r.now += 10).is_ok());
    CHECK(r.say(text(kSid, "\xe2\x9a\xa0 Your AI credits balance is too low to continue.")));
    if (r.snap().open_turn != 0) CHECK(r.answer(kEnd));
    CHECK(r.snap().last_error_code == "usage-limit" && r.snap().credits.out());
    CHECK(!r.snap().credits.reset_at() && !r.snap().driver_down);
    CHECK(r.snap().open_turn == 0 && r.snap().queue.size() == 1);
    // The person's prompt arrives while the driver is closing: queued, carrying the pass, no drain yet.
    CHECK(r.mgr->submit_prompt("s", "the person tries", nullptr, false, r.now += 10).is_ok());
    CHECK(r.snap().queue.size() == 2);
    // The stop discards the person's prompt and keeps the peer's; the pass goes with what was discarded.
    CHECK(r.mgr->blank_slate("s").is_ok());
    CHECK(r.snap().stopped_by_person && r.snap().queue.size() == 1);
    CHECK(r.snap().queue.front().text == "old peer" && r.snap().queue.front().is_peer);
    // A sibling's lift ends the stop with no new prompt here: the old peer waits for a real check.
    CHECK(r.mgr->end_stop_by_person("s", r.now += 10).is_ok());
    for (int i = 0; i < 40; ++i) CHECK(r.poll());
    CHECK(r.snap().open_turn == 0 && r.snap().queue.size() == 1);
    // The person's next prompt is the check: the waiting peer goes first on the fresh driver.
    CHECK(r.submit("the person tries again"));
    CHECK(r.snap().open_turn != 0 && r.wrote("old peer") == 1);
    std::printf("  PASS stop_discards_the_no_reset_pass\n");
}

// An account Google wants verified is shown once and never retried, even past the exit of the process nexus
// ended for the spent host: the exit owes no recovery, records no driver_exit, keeps the shown error, and starts
// nothing (no go-on ever restarts the driver or shows the link again).
void verification_exit_owes_no_recovery() {
    const JsonValue f = fixture("antigravity-validation-required.json");
    Rig r(Harness::Antigravity);
    CHECK(r.ok && r.submit("work"));
    for (const auto& c : *f.get("acp_reply_chunks")->as_array()) CHECK(r.say(text(kSid, *c.as_string())));
    CHECK(r.answer(f.get("acp_prompt_result")->dump()));
    CHECK(r.snap().open_turn == 0 && r.snap().last_error_code == "account-verification");
    CHECK(!r.snap().credits.out() && !r.snap().driver_down && r.snap().queue.empty());
    const std::string shown = r.ai_text();
    // This Rig feeds no Cloud Code answer, so the driver has no one-time link to give: the person is told
    // the bare accounts.google.com (the markdown link needs the harness's validation_url). Shown once.
    constexpr const char* kLink = "https://accounts.google.com";
    std::size_t links = 0;
    for (std::size_t at = shown.find(kLink); at != std::string::npos; at = shown.find(kLink, at + 1)) ++links;
    if (links != 1) std::fprintf(stderr, "verification_exit: links=%zu shown=%s\n", links, shown.c_str());
    CHECK(links == 1);
    const std::size_t started = r.wrote("session/new");
    CHECK(started == 1);
    // Past the first recovery backoff the link is shown no second time and no driver starts again.
    for (int i = 0; i < 600; ++i) CHECK(r.poll());
    CHECK(r.snap().open_turn == 0 && r.snap().queue.empty());
    CHECK(r.snap().last_error_code == "account-verification" && !r.snap().driver_down);
    // The process nexus ended for the spent host exits: still nothing is owed, shown, or started.
    r.host.exit_all(1);
    for (int i = 0; i < 6; ++i) CHECK(r.poll());
    for (int i = 0; i < 600; ++i) CHECK(r.poll());
    CHECK(r.snap().open_turn == 0 && r.snap().queue.empty());
    CHECK(r.snap().last_error_code == "account-verification" && !r.snap().driver_down);
    CHECK(r.wrote("session/new") == started);
    CHECK(r.ai_text() == shown);
    std::printf("  PASS verification_exit_owes_no_recovery\n");
}

// A driver that dies with its turn open, nexus having ended nothing, is a failure of its own: driver_exit is
// recorded, the driver is marked down, and the cut turn's recovery is owed and runs.
void unexpected_death_owes_recovery() {
    Rig r(Harness::Antigravity);
    CHECK(r.ok && r.submit("work"));
    CHECK(r.snap().open_turn != 0);
    r.host.inject_crash_all(9);
    for (int i = 0; i < 6; ++i) CHECK(r.poll());
    CHECK(r.snap().open_turn == 0 && r.snap().last_error_code == "driver_exit");
    CHECK(r.snap().last_error_message.find("signal 9") != std::string::npos);
    CHECK(r.snap().driver_down && r.snap().return_owed == 1);
    for (int i = 0; i < 600; ++i) CHECK(r.poll());
    CHECK(r.snap().open_turn != 0);  // the owed go-on opened on a fresh driver
    std::printf("  PASS unexpected_death_owes_recovery\n");
}

// Finding 2: a message steered into an Antigravity turn is given back when the prompt is refused by an RPC error,
// and the process ends with what it ran. The steered message runs on the fresh process.
void agy_rpc_refusal_gives_steers_back_and_ends_the_process() {
    Rig r(Harness::Antigravity);
    CHECK(r.ok && r.submit("work") && r.say(text(kSid, "Some words.")));
    // A step boundary ends the generation, so the queued steer may go (adapters' can_dispatch_queued_steer).
    CHECK(r.say(update("session/update", kSid,
                       R"({"sessionUpdate":"tool_call","toolCallId":"t","title":"look","status":"completed"})")));
    CHECK(r.mgr->steer_open_turn("s", "and this too", true, nullptr, r.now).is_ok());
    r.now += 300;  // past Antigravity's idle settle (250 ms), so the queued steer may go
    CHECK(r.poll() && r.poll());
    CHECK(r.wrote("and this too") == 1);
    CHECK(r.refuse(R"json({"code":-32603,"message":"Agent RPC failure: prompt refused (try again)"})json"));
    CHECK(r.snap().open_turn == 0 && r.snap().last_error_code == "driver_turn_failed");
    CHECK(r.snap().last_error_message.find("prompt refused") != std::string::npos);
    CHECK(r.ai_text().find("Some words.") != std::string::npos);
    CHECK(r.snap().queue.size() == 1 && r.snap().queue.front().text == "and this too");
    for (int i = 0; i < 4; ++i) CHECK(r.poll());
    CHECK(r.wrote("session/load") == 1 && r.snap().queue.empty() && r.snap().open_turn != 0);
    std::printf("  PASS agy_rpc_refusal_gives_steers_back_and_ends_the_process\n");
}

// Finding 3: reply text is the model's to write, so an answer that quotes the notice whole in mid-reply is said
// as it is and marks no account out. The opening case is still read whole by release().
void a_quoted_notice_in_mid_reply_marks_no_account_out() {
    const std::string quoted =
        "Individual quota reached. Please upgrade your subscription to increase your limits. Resets in 1h29m53s.";
    AgyReply q;
    CHECK(q.chunk("It said: ", 1, 1000).text == "It said: ");
    CHECK(q.chunk(quoted, 1, 1000).text == quoted);
    const auto end = q.release(1, 1000);
    CHECK(!end.error && end.text.empty());
    AgyReply o;
    CHECK(o.chunk(quoted, 1, 1000).text.empty());
    const auto out = o.release(1, 1000);
    CHECK(out.error && out.error->code == proto::ErrorCode::UsageLimit && out.error->resets_at == 5394u);
    std::printf("  PASS a_quoted_notice_in_mid_reply_marks_no_account_out\n");
}

// backends.py 2708-2719 (update.release()) and 2631-2638.
void what_agy_kept_back_is_not_lost() {
    constexpr const char* kSilent =
        R"({"code":-32603,"message":"Agent executor error: model output must contain either output text or tool calls"})";
    const std::string tool = update("session/update", kSid,
                                    R"({"sessionUpdate":"tool_call","toolCallId":"t","title":"look","status":"completed"})");
    Rig out(Harness::Antigravity);
    CHECK(out.ok && out.submit("work") && out.say(tool) && out.say(text(kSid, kQuota)) && out.refuse(kSilent));
    CHECK(out.snap().last_error_code == "usage-limit" && out.snap().credits.out() && out.ai_text().empty());
    Rig words(Harness::Antigravity);
    const std::string said = "Verify your account to continue is the page's title.";
    CHECK(words.ok && words.submit("work") && words.say(tool) && words.say(text(kSid, said)) && words.refuse(kSilent));
    CHECK(words.ai_text().find(said) != std::string::npos && words.snap().last_error_code.empty());
    // agy's executor can fail on Google's demand itself: the link is for the tab, never for an error or a log.
    Rig link(Harness::Antigravity);
    CHECK(link.ok && link.submit("work"));
    CHECK(link.say(text(kSid, "agent executor error: generating and executing: transport error (PermissionDenied, HTTP 403): "
                              "Verify your account to continue.: https://accounts.google.com/v3/signin/continue?plt=ONCE")));
    if (link.snap().open_turn != 0) CHECK(link.answer(kEnd));
    CHECK(link.snap().last_error_code == "account-verification");
    CHECK(link.snap().last_error_message.find("ONCE") == std::string::npos);
    CHECK(link.ai_text().find("](https://accounts.google.com/v3/signin/continue?plt=ONCE)") != std::string::npos);
    // The answer's own refusal counts before a vaguer word of the executor's.
    Rig both(Harness::Antigravity);
    CHECK(both.ok && both.submit("work"));
    CHECK(both.say(text(kSid, "agent executor error: generating and executing: transport error")));
    CHECK(both.refuse(R"({"code":-32603,"message":"Individual quota reached. Please upgrade. Resets in 1h29m53s."})"));
    CHECK(both.snap().last_error_code == "usage-limit" && both.snap().credits.out() && both.snap().credits.reset_at() > 5000);
    // A message agy was given and had not begun goes back to the queue when a notice ends the process.
    Rig given(Harness::Antigravity);
    CHECK(given.ok && given.submit("work") && given.say(text(kSid, "Some words.")));
    CHECK(given.say(tool) && given.say(text(kSid, kQuota)));
    CHECK(given.mgr->steer_open_turn("s", "and this too", true, nullptr, given.now).is_ok());
    given.now += 400;
    CHECK(given.poll() && given.poll() && given.wrote("and this too") == 1 && given.answer(kEnd));
    CHECK(given.snap().last_error_code == "usage-limit" && given.snap().queue.size() == 1 &&
          given.snap().queue.front().text == "and this too");
    std::printf("  PASS what_agy_kept_back_is_not_lost\n");
}

void a_periods_end_with_an_offset() {
    // A real billing answer also names the tier, which the account check kept by this port reads.
    Rig r(Harness::Grok, R"({"on_demand_enabled":false,"subscription_tier":"SuperGrok",)"
                         R"("config":{"creditUsagePercent":100,"currentPeriod":)"
                         R"({"start":"2026-12-01T00:00:00-08:00","end":"2026-12-08T00:00:00-08:00"}}})");
    CHECK(r.ok && r.submit("work") && r.refuse(kInternalError) && r.poll());
    CHECK(r.snap().credits.reset_at() == kPeriodEnd + 8 * 3600);
    std::printf("  PASS a_periods_end_with_an_offset\n");
}

// driver.py 1399-1400: what Grok said goes to the server's log redacted, as everything the session keeps is.
void a_refusal_is_logged_redacted() {
    struct Hide final : TurnStreamRedactor {
        std::string all;
        std::string feed(std::string_view s) override {
            all += s;
            return {};
        }
        std::string finish() override {
            const std::string key = "sk-proj-SECRET";
            for (auto at = all.find(key); at != std::string::npos; at = all.find(key)) all.replace(at, key.size(), "[key]");
            return std::exchange(all, {});
        }
        bool mark_cut() override { return false; }
        std::vector<std::size_t> take_cuts() override { return {}; }
        bool holds_input() const override { return !all.empty(); }
    };
    Rig r;
    r.mgr->set_turn_redactor_factory([] { return std::make_unique<Hide>(); });
    CHECK(r.ok && r.submit("work"));
#if !defined(_WIN32)
    std::fflush(stderr);
    const int kept = ::dup(2);
    const char* path = "acp-refusals-stderr.txt";
    const int file = ::open(path, O_CREAT | O_TRUNC | O_WRONLY, 0600);
    CHECK(kept >= 0 && file >= 0 && ::dup2(file, 2) == 2);
#endif
    const bool refused = r.refuse(R"({"code":-32603,"message":"Incorrect API key sk-proj-SECRET, not xai-abcdefghijklmnopqrstuvwx of ada@example.com","data":"sk-proj-SECRET"})");
#if !defined(_WIN32)
    std::fflush(stderr);
    CHECK(::dup2(kept, 2) == 2 && ::close(kept) == 0 && ::close(file) == 0);
    std::ifstream in(path);
    std::stringstream log;
    log << in.rdbuf();
    std::remove(path);
    CHECK(log.str().find("grok refused session/prompt: Incorrect API key [key], not [redacted] of [email]; code -32603; data \"[key]\"") != std::string::npos);
    CHECK(log.str().find("SECRET") == std::string::npos);
#endif
    CHECK(refused);
    std::printf("  PASS a_refusal_is_logged_redacted\n");
}

// Not met yet: with no link in agy's own words, v1 asks Cloud Code for it (tell_verification, backends.py 355-370). v2
// makes no such request, so the person is told how to find it, without the link. Expected to fail at that one check.
// Returns whether the link is the one Cloud Code gives: the Rig must be destroyed normally, so a V1-NOT-MET
// is returned, never exited (std::exit would skip the Rig and tear statics down while the manager still lives).
bool the_link_cloud_code_gives() {
    Rig r(Harness::Antigravity);
    CHECK(r.ok && r.submit("work") && r.say(text(kSid, "\xe2\x9a\xa0 Verification Required")) && r.answer(kEnd));
    CHECK(r.snap().last_error_code == "account-verification");
    if (r.ai_text().find("[Verify your account](https://accounts.google.com") == std::string::npos) {
        std::printf("ACP_REFUSALS cloud_code_link V1-NOT-MET\n");
        return false;
    }
    return true;
}

int main(int argc, char** argv) {
    if (argc > 1 && std::string(argv[1]) == "cloud_code_link") {
        return the_link_cloud_code_gives() ? 0 : 1;
    }
    // Every case, or the one named.
    const std::pair<const char*, void (*)()> cases[] = {
        {"wait_words", the_wait_words_give_a_time},
        {"own_words", the_ais_own_words_are_never_a_notice},
        {"throttle", every_recorded_throttle_is_a_rate_limit},
        {"agy_quota", antigravity_out_of_quota_holds_the_account},
        {"verification", an_unverified_account_shows_the_link},
        {"model_quota", one_models_quota_is_only_a_failed_turn},
        {"executor", an_executor_error_ends_the_turn_and_the_process},
        {"grok_internal", groks_internal_error_is_out_of_credits_when_the_billing_says_so},
        {"waits", a_refusal_that_waits_ends_its_turn_once},
        {"no_reset_hold", no_reset_limit_holds_the_queue},
        {"no_reset_empty", no_reset_empty_queue_new_prompt_opens},
        {"no_reset_failed_start", no_reset_failed_start_keeps_the_pass},
        {"stop_discards_pass", stop_discards_the_no_reset_pass},
        {"verification_exit", verification_exit_owes_no_recovery},
        {"unexpected_death", unexpected_death_owes_recovery},
        {"agy_rpc_give_back", agy_rpc_refusal_gives_steers_back_and_ends_the_process},
        {"quoted_notice", a_quoted_notice_in_mid_reply_marks_no_account_out},
        {"kept_back", what_agy_kept_back_is_not_lost},
        {"log", a_refusal_is_logged_redacted},
        {"offset", a_periods_end_with_an_offset},
        {"grok_cancelled", a_grok_limit_inside_a_cancelled_answer_is_a_limit},
    };
    for (const auto& [name, run] : cases) {
        if (argc < 2 || std::string(argv[1]) == name) run();
    }
    std::printf("acp refusals: all passed\n");
    return 0;
}

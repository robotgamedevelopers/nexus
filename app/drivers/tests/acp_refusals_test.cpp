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

namespace {

using namespace nexus::app::drivers;
using namespace nexus::app::drivers::grok_rig;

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
        CHECK(r.submit("another model") && r.snap().open_turn != 0);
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

int main(int argc, char** argv) {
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
        {"grok_cancelled", a_grok_limit_inside_a_cancelled_answer_is_a_limit},
    };
    for (const auto& [name, run] : cases) {
        if (argc < 2 || std::string(argv[1]) == name) run();
    }
    std::printf("acp refusals: all passed\n");
    return 0;
}

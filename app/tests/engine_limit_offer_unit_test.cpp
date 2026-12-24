// What the limit choice offers (app/engine/limit_offer.h) and which accounts may be offered (AiFacts), as v1.0.80's
// offerLimitChoice, subscriptionsFor and nextSubscription (src/sync/hub.cpp:5560, :3348, :5118): a store in memory,
// made-up accounts, and a game whose answers the test gives.
#include "app/engine/ai_facts.h"
#include "app/engine/limit_offer.h"
#include "app/store/fs.h"

#include <cstdio>
#include <cstdlib>
#include <memory>
#include <optional>
#include <string>
#include <vector>

namespace {

using namespace nexus::app;
using Names = std::vector<std::string>;

void check(bool ok, const char* what) {
    if (ok) return;
    std::fprintf(stderr, "LIMIT OFFER FAILED: %s\n", what);
    std::exit(1);
}

drivers::SessionSnapshot at_limit(drivers::Harness harness = drivers::Harness::Claude) {
    drivers::SessionSnapshot snap;
    snap.config.ai_name = "ada";
    snap.config.harness = harness;
    snap.config.account = "one";
    snap.config.model = "fable";
    drivers::note_model_limit(snap);
    return snap;
}

void the_accounts() {
    store::MemFs fs;
    std::unique_ptr<store::Store> st;
    check(store::Store::open(fs, "accounts", store::OpenOptions{}, st).is_ok(), "store");
    engine::AiFactsConfig config;
    const auto add = [&](const char* name, const char* provider, migration::V1Billing billing) {
        migration::V1Account a;
        a.name = name;
        a.provider = provider;
        a.billing = billing;
        config.registry.accounts.push_back(a);
    };
    add("one", "claude", migration::V1Billing::Subscription);
    add("metered", "claude", migration::V1Billing::Api);
    add("two", "claude", migration::V1Billing::Subscription);
    add("other", "codex", migration::V1Billing::Subscription);
    add("loose", "claude", migration::V1Billing::Subscription);
    migration::V1Ai ai;
    ai.name = "ada";
    ai.accounts = {"two", "metered", "other", "one"};
    config.registry.ais.push_back(ai);
    engine::AiFacts facts(*st, config, nullptr);
    check(facts.open().is_ok(), "open");
    check(facts.linked("ada") == ai.accounts && facts.linked("nobody").empty(), "in link order");
    check(facts.usable_subscriptions("ada", "claude") == Names{"two", "one"},
          "no API account, no other provider's, none that is not linked");
    check(facts.usable("ada", "metered") && !facts.usable("ada", "loose"), "usable: linked and signed in, however billed");
    drivers::SessionSnapshot refused;
    refused.config.ai_name = "ada";
    refused.config.account = "two";
    facts.session_seen(refused, 1, true);
    refused.sign_in_held = true;    // its provider refuses it in this run
    facts.session_seen(refused, 1, true);
    check(facts.usable_subscriptions("ada", "claude") == Names{"one"} && !facts.usable("ada", "two"), "a refused login is not");
    facts.signed_in("two");
    drivers::SessionSnapshot out;
    out.config.ai_name = "ada";
    out.config.account = "one";
    out.credits.limit_reported(1800000000u, "one");
    out.credits.exhausted();
    facts.session_seen(out, 2, true);
    check(facts.usable_subscriptions("ada", "claude") == Names{"two"}, "nor one a session found out of credits");
}

void the_offer() {
    engine::LimitOffers offers;
    int asked = 0;
    std::string account = "two", model = "opus", told;
    bool fails = false;
    const auto ask = [&](const char* fn, const std::string& args) -> std::optional<std::string> {
        ++asked;
        if (fails) return std::nullopt;
        if (std::string(fn) == "account_after_limit") {
            told = args;
            return account;
        }
        return model;
    };
    const engine::LimitOfferInputs in{{"one", "two", "three"}, {"one", "two", "three"}, true};
    auto snap = at_limit();
    snap.model_limit.spent_accounts = {"three", "one"};
    auto got = offers.offer(snap, 7, in, 1, ask);
    check(got && got->request == snap.next_turn && got->owner == "one" && got->account == "two" && got->model == "opus", "both");
    check(told == R"([{"current":"one","linked":["one","two","three"],"eligible":["two"]}])",
          "neither the current account nor one at this limit already is eligible");
    check(asked == 2 && offers.offer(snap, 7, in, 1, ask) == got && asked == 2, "the game is asked once for the same facts");

    // An answer that may not be offered is none; an edited script is asked again.
    account = "three";
    model = "fable";
    got = offers.offer(snap, 7, in, 2, ask);
    check(got && got->account.empty() && got->model.empty(), "an account at its limit, and the model at its limit");
    model = std::string(65, 'x');
    check(offers.offer(snap, 7, in, 3, ask)->model.empty(), "a model too long for a setting");
    model = "a\nb";
    check(offers.offer(snap, 7, in, 4, ask)->model.empty(), "or not printable");

    // This account signed out: no model on it.
    model = "opus";
    auto gone = in;
    gone.current_usable = false;
    check(offers.offer(snap, 7, gone, 5, ask)->model.empty(), "no other model on an account that is signed out");

    // Another harness: the pause with nothing to choose, and the game is not asked.
    asked = 0;
    const auto codex = offers.offer(at_limit(drivers::Harness::Codex), 8, in, 1, ask);
    check(codex && codex->owner == "one" && codex->account.empty() && codex->model.empty() && asked == 0, "Claude's alone");

    // A script that fails is asked again, and not for ever.
    fails = true;
    check(offers.offer(snap, 7, in, 6, ask)->model.empty(), "nothing to offer from a script that failed");
    fails = false;
    check(offers.offer(snap, 7, in, 6, ask)->model == "opus", "asked again at the next look");
    fails = true;
    asked = 0;
    for (int i = 0; i < 40; ++i) (void)offers.offer(snap, 7, in, 7, ask);
    check(asked == 10, "five times in all");

    snap.model_limit.waiting = false;
    check(!offers.offer(snap, 7, in, 5, ask), "nothing waits");
}

}  // namespace

int main() {
    the_accounts();
    the_offer();
    std::puts("limit offer: ok");
    return 0;
}

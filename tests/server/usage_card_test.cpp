// The usage card, LOCKED (AGENTS.md "The usage card"; owner, 2026-12-08: "This usage dialog is *NOT SUBJECT TO
// CHANGE*", "It is finished.", "LOCK THIS IN", "never change this again."). Every case of the shared corpus
// (tests/driver/usage_card_cases.json), for every harness, from what the harness's code gives the server (a lookup
// helper's stdout or exit, or the driver's quota lines, which drivers/rpc/test_usage_card_cases.py derives from each
// provider answer) through the server's real parse (usageLookupOutcome, decodeDriverMessage), the hub and the shipped
// server policy (conversation.star) to the card's text: exactly "Usage x% used" on every harness, Claude's "Weekly x%
// used" and its Fable line only when supplied, and nothing at all, with a server log line, when no percentage is known.
// The person asks the way they do, /usage in the session; the lookup limits are the hub's own. No process, no time,
// no socket, no network: the clock is the hub's argument and the corpus a file of this checkout.

#include <cstdio>
#include <fstream>
#include <memory>
#include <regex>
#include <set>
#include <sstream>
#include <string>
#include <vector>

#include "accounts/registry.h"
#include "driver/protocol.h"
#include "pr/json.h"
#include "server/usage_lookup.h"
#include "sync/actions.h"
#include "sync/hub.h"

namespace {

using namespace nexus;
using namespace nexus::sync;

int failures = 0;

#define CHECK(cond)                                                                       \
    do {                                                                                  \
        if (!(cond)) {                                                                    \
            std::fprintf(stderr, "%s:%d: CHECK failed: %s\n", __FILE__, __LINE__, #cond); \
            ++failures;                                                                   \
        }                                                                                 \
    } while (0)

// Said with every failure, so a change that breaks the card meets the owner's rule.
const char* const kLocked = "LOCKED: AGENTS.md \"The usage card\" (owner, 2026-12-08: \"This usage dialog is *NOT "
                            "SUBJECT TO CHANGE*\", \"never change this again.\"): the card is exactly \"Usage x% used\" on every "
                            "harness, Claude's \"Weekly x% used\" and \"Fable y% used\" only when supplied, and nothing when "
                            "no percentage is known";

struct Case {
    std::string name, harness, card;
    bool hasLookup = false, hasExit = false;
    std::string lookup;
    int exit = 0;
    std::vector<std::string> quota;
};

std::string str(PrStringView v) { return v.data ? std::string(v.data, v.size) : std::string(); }

std::vector<Case> corpus() {
    std::ifstream in(std::string(NEXUS_SOURCE_DIR) + "/tests/driver/usage_card_cases.json", std::ios::binary);
    std::ostringstream text;
    text << in.rdbuf();
    const std::string json = text.str();
    std::unique_ptr<PrJson, decltype(&prJsonDestroy)> doc(prJsonCreate(), prJsonDestroy);
    std::vector<Case> out;
    if (!prJsonParse(doc.get(), PrStringView{json.data(), json.size()}, nullptr)) {
        std::fprintf(stderr, "usage_card_cases.json does not parse\n");
        ++failures;
        return out;
    }
    auto* d = doc.get();
    const auto member = [&](uint32_t at, const char* key) {
        return prJsonMember(d, at, PrStringView{key, std::char_traits<char>::length(key)});
    };
    const auto cases = member(0, "cases");
    for (uint32_t i = 0; i < prJsonCount(d, cases); ++i) {
        const auto item = prJsonElement(d, cases, i);
        Case c;
        c.name = str(prJsonString(d, member(item, "name")));
        c.harness = str(prJsonString(d, member(item, "harness")));
        c.card = str(prJsonString(d, member(item, "card")));
        if (const auto lookup = member(item, "lookup"); prJsonKind(d, lookup) == PrJsonKind_String) {
            c.hasLookup = true;
            c.lookup = str(prJsonString(d, lookup));
        }
        if (const auto exit = member(item, "exit"); prJsonKind(d, exit) == PrJsonKind_String) {
            c.hasExit = true;
            c.exit = std::stoi(str(prJsonString(d, exit)));
        }
        if (const auto quota = member(item, "quota"); prJsonKind(d, quota) == PrJsonKind_Array) {
            for (uint32_t q = 0; q < prJsonCount(d, quota); ++q)
                c.quota.push_back(str(prJsonString(d, prJsonElement(d, quota, q))));
        }
        out.push_back(std::move(c));
    }
    return out;
}

Action act(ActionKind kind, SessionId session, std::string text) {
    Action a;
    a.kind = kind;
    a.session = session;
    a.text = std::move(text);
    return a;
}

// One AI, ada, on one account of `harness` (a Claude one with a verified email, so it has a lookup), signed in.
struct World {
    MemoryStore store;
    Hub hub{store};
    std::uint64_t now = 1'796'000'000'000;
    std::vector<std::string> logged;
    explicit World(const std::string& harness) {
        hub.goalsWith([this] { return now; });
        hub.quietLogWith([this](const std::string& line) { logged.push_back(line); });
        hub.probeSignInWith([](const accounts::Account&) { return true; });
        Action ensure;
        ensure.kind = ActionKind::Ensure;
        ensure.aiName = "ada";
        CHECK(hub.apply(ensure));
        accounts::Registry registry;
        accounts::Account a;
        a.name = "acct";
        a.provider = harness;
        a.email = harness == "claude" ? "ada@example.test" : "";
        a.billing = accounts::Billing::Subscription;
        registry.accounts = {a};
        registry.ais = {accounts::AI{"ada", {"acct"}, "acct"}};
        hub.useAccounts(registry, nullptr);
        hub.adoptDefaults();
        hub.reportSignedIn("acct", true);
        CHECK(store.find(1) && store.find(1)->info.account == "acct");
        hub.takeUsageAsked();
    }
    std::size_t entries() { return store.find(1)->transcript.size(); }
};

// The card the person sees for `c`, asked as they ask: "" when nothing was drawn.
std::string cardOf(const Case& c, bool* loggedNothing) {
    World w(c.harness);
    const std::size_t before = w.entries();
    if (c.hasLookup || c.hasExit) {
        // The person's /usage starts the account's lookup (one per account per five minutes), and its answer waits for
        // the lookup's end, which the server reports from the helper's run through its real parse.
        CHECK(w.hub.apply(act(ActionKind::Send, 1, "/usage")));
        const auto asked = w.hub.takeUsageAsked();
        if (asked != std::set<std::string>{"acct"}) {
            std::fprintf(stderr, "%s: /usage did not start the account's lookup\n", c.name.c_str());
            ++failures;
        }
        CommandResult run;
        run.end = CommandResult::End::Exited;
        run.code = c.hasExit ? c.exit : 0;
        run.out = c.hasLookup ? c.lookup + "\n" : std::string();
        const UsageLookupOutcome outcome = usageLookupOutcome(run);
        w.now += 3000;
        w.hub.usageLooked("acct", outcome.reading, outcome.end);
    } else {
        // The driver's quota lines, decoded as the server decodes a driver's output, reach the hub; then /usage.
        for (const std::string& line : c.quota) {
            const auto decoded = driver::decodeDriverMessage(line);
            const auto* quota = decoded.message ? std::get_if<driver::Quota>(&*decoded.message) : nullptr;
            if (!quota) {
                std::fprintf(stderr, "%s: %s is no quota line: %s\n", c.name.c_str(), line.c_str(), decoded.error.c_str());
                ++failures;
                continue;
            }
            w.hub.reportQuota("acct", quota->minutes, quota->usedPercent, quota->model);
        }
        CHECK(w.hub.apply(act(ActionKind::Send, 1, "/usage")));
        // A harness with a lookup answers at its end; one that reads nothing leaves the driver's readings to show.
        for (const std::string& name : w.hub.takeUsageAsked())
            w.hub.usageLooked(name, std::nullopt, {LookupEnd::NoLookup, 0, "not_rpc_driver"});
    }
    *loggedNothing = false;
    for (const std::string& line : w.logged)
        *loggedNothing = *loggedNothing || line.find("/usage: no usage percentage known, nothing shown") != std::string::npos;
    const auto* s = w.store.find(1);
    if (s->transcript.size() == before) return {};
    if (s->transcript.size() != before + 1) {
        std::fprintf(stderr, "%s: /usage drew %zu entries\n", c.name.c_str(), s->transcript.size() - before);
        ++failures;
    }
    const std::string text = s->transcript.back()->text;
    // The card's mark, which the window never draws (view.cpp), then its lines.
    const std::string mark = "**Usage**\n";
    if (!text.starts_with(mark)) return "(not a usage card) " + text;
    return text.substr(mark.size());
}

// The shapes the lock allows, and nothing else.
bool lockedShape(const std::string& harness, const std::string& card) {
    if (card.empty()) return true;
    static const std::regex claude("Weekly (100|[1-9]?[0-9])% used(\nFable (100|[1-9]?[0-9])% used)?");
    static const std::regex other("Usage (100|[1-9]?[0-9])% used");
    return std::regex_match(card, harness == "claude" ? claude : other);
}

}  // namespace

int main() {
    const auto cases = corpus();
    std::set<std::string> harnesses;
    bool claudeWithFable = false, claudeWithoutFable = false;
    for (const Case& c : cases) {
        harnesses.insert(c.harness);
        claudeWithFable = claudeWithFable || (c.harness == "claude" && c.card.find("\nFable ") != std::string::npos);
        claudeWithoutFable = claudeWithoutFable || (c.harness == "claude" && c.card.starts_with("Weekly ") &&
                                                    c.card.find('\n') == std::string::npos);
        if (!lockedShape(c.harness, c.card)) {
            std::fprintf(stderr, "%s: the corpus's card %s is not the locked shape. %s\n", c.name.c_str(), c.card.c_str(), kLocked);
            ++failures;
        }
        bool loggedNothing = false;
        const std::string card = cardOf(c, &loggedNothing);
        if (card != c.card || !lockedShape(c.harness, card)) {
            std::fprintf(stderr, "%s (%s): /usage drew\n  [%s]\nwant\n  [%s]\n%s\n", c.name.c_str(), c.harness.c_str(),
                         card.c_str(), c.card.c_str(), kLocked);
            ++failures;
        }
        // Nothing known: nothing drawn, and the server log says so.
        if (c.card.empty() && !loggedNothing) {
            std::fprintf(stderr, "%s: nothing was shown and the server log did not say so\n", c.name.c_str());
            ++failures;
        }
        std::printf("%s %s (%s): %s\n", card == c.card ? "ok  " : "FAIL", c.name.c_str(), c.harness.c_str(),
                    card.empty() ? "(nothing drawn)" : card.c_str());
    }
    // Every harness nexus drives has its cases, Claude with and without a Fable value.
    for (const char* harness : {"claude", "codex", "antigravity", "grok", "muse"}) {
        if (!harnesses.contains(harness)) {
            std::fprintf(stderr, "the corpus has no case for %s. %s\n", harness, kLocked);
            ++failures;
        }
    }
    CHECK(claudeWithFable && claudeWithoutFable);
    if (failures != 0) {
        std::fprintf(stderr, "usage_card: %d check(s) failed. %s\n", failures, kLocked);
        return 1;
    }
    std::printf("usage_card: every harness's card is the locked text\n");
    return 0;
}

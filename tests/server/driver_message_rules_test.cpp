// The rules that give a driver's error its message id (policy/rules/server/classify.star, server/driver_messages.h),
// driven by one shared case table (tests/server/driver_message_cases.json): each case must be classified by the rule
// it names and give its id, through the server (driverMessageId) and through the policy (decide driver_message_rule);
// every rule has a case, so a rule dropped, moved or changed fails; and an applied policy edit changes the next
// classification with no rebuild, a bundle that cannot answer leaving the packaged rules to. Files go in the working
// directory only; no time, sockets or network.

#include <cstdio>
#include <filesystem>
#include <fstream>
#include <memory>
#include <set>
#include <sstream>
#include <string>
#include <vector>

#include "policy/host.h"
#include "policy/stale.h"
#include "pr/json.h"
#include "server/driver_messages.h"

namespace {

using namespace nexus;
using namespace nexus::server;

int failures = 0;

void check(bool ok, const std::string& what, const std::string& got = {}) {
    if (ok) return;
    ++failures;
    std::fprintf(stderr, "FAIL %s%s%s\n", what.c_str(), got.empty() ? "" : ": got ", got.c_str());
}

std::string read(const std::filesystem::path& path) {
    std::ifstream in(path, std::ios::binary);
    std::stringstream s;
    s << in.rdbuf();
    return s.str();
}

void write(const std::string& path, const std::string& text) {
    std::ofstream out(path, std::ios::binary | std::ios::trunc);
    out << text;
}

PrStringView pr(std::string_view s) { return {s.data(), s.size()}; }

struct Case {
    int rule;
    std::string id, code, cause;
};

std::vector<Case> cases() {
    const std::string text = read(std::filesystem::path(NEXUS_SOURCE_DIR) / "tests/server/driver_message_cases.json");
    std::unique_ptr<PrJson, decltype(&prJsonDestroy)> doc(prJsonCreate(), prJsonDestroy);
    auto* d = doc.get();
    std::vector<Case> out;
    if (!prJsonParse(d, pr(text), nullptr)) {
        check(false, "tests/server/driver_message_cases.json is JSON");
        return out;
    }
    const auto list = prJsonMember(d, 0, pr("cases"));
    const auto field = [&](uint32_t item, const char* key) {
        const auto s = prJsonString(d, prJsonMember(d, item, pr(key)));
        return std::string(s.data, s.size);
    };
    for (uint32_t i = 0; list != kPrJsonMissing && i < prJsonCount(d, list); ++i) {
        const auto item = prJsonElement(d, list, i);
        out.push_back({static_cast<int>(prJsonNumber(d, prJsonMember(d, item, pr("rule")), -2)), field(item, "id"),
                       field(item, "code"), field(item, "cause")});
    }
    return out;
}

std::string context(const Case& c) {
    std::unique_ptr<PrJsonWriter, decltype(&prJsonWriterDestroy)> w(prJsonWriterCreate(), prJsonWriterDestroy);
    prJsonWriterBeginObject(w.get());
    prJsonWriterKey(w.get(), pr("code"));
    prJsonWriterString(w.get(), pr(c.code));
    prJsonWriterKey(w.get(), pr("cause"));
    prJsonWriterString(w.get(), pr(c.cause));
    prJsonWriterEndObject(w.get());
    const auto t = prJsonWriterText(w.get());
    return std::string(t.data, t.size);
}

// How many rules the packaged policy holds (decide driver_message_rules).
int ruleCount(policy::Host& host) {
    std::string why;
    const std::string answer = host.decide("", "driver_message_rules", "{}", why);
    std::unique_ptr<PrJson, decltype(&prJsonDestroy)> doc(prJsonCreate(), prJsonDestroy);
    check(why.empty(), "the packaged rules answer driver_message_rules", why);
    if (!prJsonParse(doc.get(), pr(answer), nullptr) || prJsonKind(doc.get(), 0) != PrJsonKind_Array) return -1;
    return static_cast<int>(prJsonCount(doc.get(), 0));
}

std::string label(const Case& c) { return "[" + c.code + "] \"" + c.cause + "\""; }

// Every case is classified by the rule it names and gives its id; every rule has a case; every id has a case.
void every_rule_has_its_cases() {
    const auto all = cases();
    check(all.size() >= 100, "the case table holds a case for every code and word", std::to_string(all.size()));
    policy::Host host("server");
    const int rules = ruleCount(host);
    check(rules == 29, "the packaged rules hold 29 rules (a rule added or dropped comes with its cases here)",
          std::to_string(rules));
    std::set<int> covered;
    std::set<std::string> ids;
    for (const Case& c : all) {
        const std::string_view id = driverMessageId(c.code, c.cause);
        check(id == c.id, "the id of " + label(c) + " is " + c.id, std::string(id));
        std::string why;
        const std::string rule = host.decide("", "driver_message_rule", context(c), why);
        check(why.empty() && rule == std::to_string(c.rule),
              "rule " + std::to_string(c.rule) + " classifies " + label(c), why.empty() ? rule : why);
        covered.insert(c.rule);
        ids.insert(c.id);
    }
    for (int r = 0; r < rules; ++r) {
        check(covered.count(r) == 1, "rule " + std::to_string(r) + " has a case in driver_message_cases.json");
    }
    std::set<std::string> listed;
    for (const auto id : driverMessageIds()) listed.insert(std::string(id));
    check(listed == ids, "driverMessageIds is the cases' ids, unrecognized among them");
}

void replace(std::string& text, const std::string& from, const std::string& to) {
    const auto at = text.find(from);
    check(at != std::string::npos, "the packaged bundle holds " + from);
    if (at != std::string::npos) text.replace(at, from.size(), to);
}

// An applied edit of classify.star changes the next classification, with no rebuild; a bundle that cannot answer
// (one that does not compile, an older one with no driver_message) leaves the packaged rules to answer.
void a_policy_edit_reclassifies_without_a_rebuild() {
    const std::string path = "classify-reload.bundle.json";
    std::string why;
    const std::string packaged = policy::packagedBundle("server", why);
    check(why.empty() && !packaged.empty(), "the packaged server bundle is readable", why);

    std::remove(path.c_str());
    classifyWith([path] { return path; });
    check(driverMessageId("other", "Rate limit reached") == "rate_limited",
          "no bundle at the path: the packaged rules");

    write(path, packaged);
    check(driverMessageId("other", "Rate limit reached") == "rate_limited", "the applied packaged bundle: the same id");

    // The rule's id renamed, and a new rule ahead of the rest: in a bundle's sources the module is JSON text.
    std::string edited = packaged;
    replace(edited, "{\\\"id\\\": \\\"rate_limited\\\"", "{\\\"id\\\": \\\"slow_down\\\"");
    replace(edited, "RULES = [\\n", "RULES = [\\n    {\\\"id\\\": \\\"disk_full\\\", \\\"codes\\\": [], "
                                    "\\\"words\\\": [\\\"no space left\\\"]},\\n");
    write(path, edited);
    check(driverMessageId("other", "Rate limit reached") == "slow_down", "the edited bundle's id, at the next error",
          std::string(driverMessageId("other", "Rate limit reached")));
    check(driverMessageId("harness", "write failed: No space left on device") == "disk_full",
          "the edited bundle's new rule");
    bool listed = false;
    for (const auto id : driverMessageIds()) listed = listed || id == "disk_full";
    check(listed, "driverMessageIds lists the edited bundle's new id");

    // A bundle that does not compile: the packaged rules answer, and the log says why.
    std::string broken = packaged;
    replace(broken, "def rule_of(code, cause):", "def rule_of(code, cause)");
    write(path, broken);
    check(driverMessageId("other", "Rate limit reached") == "rate_limited", "a broken bundle: the packaged rules");

    // An older bundle, from before driver_message: the packaged rules answer.
    std::string older = packaged;
    replace(older, "if event == \\\"driver_message\\\":", "if event == \\\"no_such_event\\\":");
    write(path, older);
    check(driverMessageId("other", "Rate limit reached") == "rate_limited", "an older bundle: the packaged rules");

    // The edit again, then the server gone: the packaged rules.
    write(path, edited);
    check(driverMessageId("other", "Rate limit reached") == "slow_down", "the edit, read again");
    classifyWith({});
    check(driverMessageId("other", "Rate limit reached") == "rate_limited", "no bundle path: the packaged rules");
    std::remove(path.c_str());
}

} // namespace

int main() {
    every_rule_has_its_cases();
    a_policy_edit_reclassifies_without_a_rebuild();
    if (failures != 0) {
        std::fprintf(stderr, "%d check(s) failed\n", failures);
        return 1;
    }
    std::printf("driver_message_rules_test: ok\n");
    return 0;
}

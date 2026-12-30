// Unit tests of /merge's model-and-effort ranking (merge_ranking.{h,cpp}; v1.0.80 tests/sync/merge_test.cpp, its
// ranking part): the highest setting and its refusal, with words that say how to fix it.
#include "app/engine/merge_ranking.h"

#include <cstdio>
#include <string>
#include <vector>

namespace {

using namespace nexus::app::engine;

int failures = 0;

#define CHECK(cond)                                                                       \
    do {                                                                                  \
        if (!(cond)) {                                                                    \
            std::fprintf(stderr, "%s:%d: CHECK failed: %s\n", __FILE__, __LINE__, #cond); \
            ++failures;                                                                   \
        }                                                                                 \
    } while (0)

void highest_setting_and_its_refusal() {
    const merge::Ranking claude{{"*haiku*", "*sonnet*", "*opus*", "*fable*"},
                                  {"low", "medium", "high", "xhigh", "max"},
                                  {"[1m]"},
                                  {},
                                  {}};
    auto c = merge::highest("claude", claude, {{"r.1", "sonnet", "max"}, {"r.2", "claude-opus-5-5", "low"}});
    CHECK(c.ok && c.model == "claude-opus-5-5" && c.effort == "max");
    c = merge::highest("claude", claude, {{"r.1", "", ""}, {"r.2", "default", ""}});
    CHECK(c.ok && c.model.empty() && c.effort.empty());  // every one the harness's default: left as it is
    c = merge::highest("claude", claude, {{"r.1", "fable", "high"}, {"r.2", "opus", "xhigh"}});
    CHECK(c.ok && c.model == "fable" && c.effort == "xhigh");
    // The newer version of one family, whichever session comes first; the 1M variant above its plain self.
    c = merge::highest("claude", claude, {{"r.1", "claude-opus-4-1", "high"}, {"r.2", "claude-opus-5-5", "high"}});
    CHECK(c.ok && c.model == "claude-opus-5-5");
    c = merge::highest("claude", claude, {{"r.1", "claude-opus-5-5", "high"}, {"r.2", "claude-opus-4-1", "high"}});
    CHECK(c.ok && c.model == "claude-opus-5-5");
    c = merge::highest("claude", claude, {{"r.1", "fable", "high"}, {"r.2", "fable[1m]", "high"}});
    CHECK(c.ok && c.model == "fable[1m]");
    // An alias is ranked by the full id the catalog resolves it to, and written as the session had it.
    merge::Catalog cat;
    cat.resolved = {{"opus", "claude-opus-5-5"}, {"opus41", "claude-opus-4-1"}};
    c = merge::highest("claude", claude, {{"r.1", "opus", "low"}, {"r.2", "opus41", "low"}}, cat);
    CHECK(c.ok && c.model == "opus");
    // A default is resolved first: the catalog's, else the ranking's. One that cannot be (the harness picks it) is
    // never downgraded: a named model is taken over it only when provably at or above every model the catalog lists.
    c = merge::highest("claude", claude, {{"r.1", "", "high"}, {"r.2", "sonnet", "high"}});
    CHECK(c.ok && c.model.empty() && c.note.find("not provably") != std::string::npos);  // no catalog: unknowable
    merge::Catalog listed;
    listed.order = {"haiku", "sonnet", "opus"};
    c = merge::highest("claude", claude, {{"r.1", "", "high"}, {"r.2", "sonnet", "high"}}, listed);
    CHECK(c.ok && c.model.empty());  // the default could be opus: sonnet would downgrade
    c = merge::highest("claude", claude, {{"r.1", "", "high"}, {"r.2", "haiku", "high"}}, listed);
    CHECK(c.ok && c.model.empty());  // default plus haiku never opens on haiku or sonnet
    c = merge::highest("claude", claude, {{"r.1", "", "high"}, {"r.2", "opus", "high"}}, listed);
    CHECK(c.ok && c.model == "opus");  // at or above anything the default could be
    cat.defaultModel = "opus";
    c = merge::highest("claude", claude, {{"r.1", "", "high"}, {"r.2", "sonnet", "high"}}, cat);
    CHECK(c.ok && c.model == "opus");
    c = merge::highest("claude", claude, {{"r.1", "opus", ""}, {"r.2", "opus", "low"}});
    CHECK(c.ok && c.effort.empty());  // the default effort could be higher than low
    c = merge::highest("claude", claude, {{"r.1", "opus", ""}, {"r.2", "opus", "max"}});
    CHECK(c.ok && c.effort == "max");  // nothing is above max
    cat.defaultEfforts = {{"opus", "high"}};
    c = merge::highest("claude", claude, {{"r.1", "opus", ""}, {"r.2", "opus", "low"}}, cat);
    CHECK(c.ok && c.effort == "high");  // the default was the higher
    merge::Ranking withDefaults = claude;
    withDefaults.defaultModel = "fable";
    withDefaults.defaultEffort = "max";
    c = merge::highest("claude", withDefaults, {{"r.1", "", ""}, {"r.2", "opus", "low"}});
    CHECK(c.ok && c.model == "fable" && c.effort == "max");
    // No ranking for the harness: refused, saying v2 keeps none for it.
    c = merge::highest("muse", std::nullopt, {{"r.1", "muse-spark-1.3", "max"}});
    CHECK(!c.ok && c.why.find("no ranking for muse") != std::string::npos);
    CHECK(merge::rankingFor("muse") == nullptr && merge::rankingFor("antigravity") == nullptr);
    CHECK(merge::rankingFor("claude") != nullptr && merge::rankingFor("codex") != nullptr &&
          merge::rankingFor("grok") != nullptr);
    c = merge::highest("claude", claude, {{"r.1", "mystery-9", "high"}});
    CHECK(!c.ok && c.why.find("mystery-9") != std::string::npos && c.why.find("r.1") != std::string::npos);
    c = merge::highest("claude", claude, {{"r.1", "opus", "ultra"}});
    CHECK(!c.ok && c.why.find("ultra") != std::string::npos);
    // Codex: no catch-all, so a model nobody ranked refuses; versions within a family; a mini below the full model.
    const merge::Ranking codex{{"gpt-5*-mini*", "gpt-5*"}, {"minimal", "low", "medium", "high", "xhigh"}, {}, {}, {}};
    c = merge::highest("codex", codex, {{"r.1", "gpt-5.1", "low"}, {"r.2", "gpt-5.4", "low"}});
    CHECK(c.ok && c.model == "gpt-5.4");
    c = merge::highest("codex", codex, {{"r.1", "gpt-5.5-mini", "xhigh"}, {"r.2", "gpt-5.4", "low"}});
    CHECK(c.ok && c.model == "gpt-5.4" && c.effort == "xhigh");
    c = merge::highest("codex", codex, {{"r.1", "gpt-6", "low"}, {"r.2", "gpt-5.4", "low"}});
    CHECK(!c.ok && c.why.find("gpt-6") != std::string::npos);
    c = merge::highest("codex", codex, {{"r.1", "gpt-5.5-codex", "low"}, {"r.2", "gpt-5.5", "low"}});
    CHECK(!c.ok && c.why.find("level") != std::string::npos);  // two models it cannot order
    // An effort the chosen model does not take falls to the highest it does, no higher.
    merge::Catalog takes;
    takes.efforts = {{"opus", {"low", "medium", "high"}}};
    c = merge::highest("claude", claude, {{"r.1", "opus", "max"}}, takes);
    CHECK(c.ok && c.effort == "high");
    CHECK(merge::matches("*OPUS*", "claude-opus-5-5") && !merge::matches("gpt-5*", "gpt-4.1"));
    CHECK((merge::version("claude-fable-5-2[1m]") == std::vector<unsigned long>{5, 2}));
    CHECK((merge::version("claude-opus-5-5-20261201") == std::vector<unsigned long>{5, 5}));
}

}  // namespace

int main() {
    highest_setting_and_its_refusal();
    if (failures != 0) {
        std::fprintf(stderr, "%d check(s) failed\n", failures);
        return 1;
    }
    std::printf("merge ranking: all checks passed\n");
}

#pragma once
// /merge's model-and-effort ranking (v1.0.80 src/sync/merge.{h,cpp} Ranking/Catalog/highest and policy/rules/config.json
// "merge" "ranking"): the merged session starts at the highest model and the highest effort found among the sources,
// each on its own. Which is highest is data per harness, kept here compiled.
//
// Deviation: v1 keeps the ranking in the policy config and its refusal words say how to add to it there; v2 keeps it
// compiled (only claude, codex and grok, exactly v1.0.80's tables) and the refusal words say v2 has no ranking for
// the harness. v2's catalog comes from the harness's own model list (drivers::HarnessCatalog), not a JSON responder
// catalog. v1's settingWords() has no v2 caller and is not ported.
#include <map>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace nexus::app::engine::merge {

// The per-harness ranking of models and efforts. `models` are family patterns ordered lowest to highest, where `*`
// stands for any run of characters and case is ignored; a model belongs to the most specific pattern it matches (the
// most characters that are not `*`; on a tie, the higher index), and no pattern catches every model, so a model nobody
// ranked refuses the merge rather than ranking lowest. Within a family the higher version wins (the numbers in the
// model's full id, a date of eight digits or more left out), then the higher `variants` entry it holds (a substring
// such as "[1m]", lowest first). Two different models still level after all that cannot be ordered, and refuse the
// merge. `efforts` are effort levels, lowest to highest. `defaultModel` and `defaultEffort`, when the harness's
// catalog does not say, name what a session with none of its own (empty or "default") runs.
struct Ranking {
    std::vector<std::string> models;
    std::vector<std::string> efforts;
    std::vector<std::string> variants;
    std::string defaultModel;
    std::string defaultEffort;
};

// What the harness's own model list says: its default model, each alias's full id ("opus" -> "claude-opus-5-5"), each
// model's default effort and the efforts each takes. Empty: it says nothing.
struct Catalog {
    std::string defaultModel;  // its "default" (none: the harness picks it, not known)
    std::vector<std::string> order;
    std::map<std::string, std::string> resolved;
    std::map<std::string, std::string> values;
    std::map<std::string, std::string> defaultEfforts;
    std::map<std::string, std::vector<std::string>> efforts;
};

// The ranking for `harness` ("claude", "codex", "grok"); none for any other harness.
const Ranking* rankingFor(std::string_view harness);

// The family of `model` (the index of its pattern), -1 for a model no pattern matches.
int family(const Ranking& ranking, std::string_view model);
// The version of a model's full id: its runs of digits before any "[", runs of eight digits or more (dates) left out.
std::vector<unsigned long> version(std::string_view model);
// The rank of `effort`, -1 for a level the ranking does not name.
int effortRank(const Ranking& ranking, std::string_view effort);
// Whether `text` matches `pattern` (`*` any run, case ignored).
bool matches(std::string_view pattern, std::string_view text);

// A session's model and effort, with the label of the session it came from.
struct Setting {
    std::string label;
    std::string model;
    std::string effort;
};
struct Choice {
    bool ok = false;
    std::string model;  // empty: every session runs the harness's default, which stays the AI's own
    std::string effort;
    std::string why;   // refused: why, in words that say how to fix it
    std::string note;  // taken: a setting left at the harness's default, and why (for the server log)
};
// The highest model and the highest effort among `settings`, each on its own, for `harness` with `ranking`
// (none: the harness has no ranking, and the merge is refused). A session's default is resolved first (the catalog's,
// else the ranking's). One that cannot be (the harness picks it) is never downgraded: a named model or effort is taken
// over it only when provably at or above everything the default could be, else the setting stays the harness's
// default (empty), and Choice::note says so.
// A model or effort the ranking does not name, or two models it cannot order, refuses too, naming the sessions, so a
// merge never quietly starts lower than a session it took in. An effort the chosen model does not take (the catalog's
// list for it) falls to the highest it does that is no higher.
Choice highest(std::string_view harness, const std::optional<Ranking>& ranking, const std::vector<Setting>& settings,
               const Catalog& catalog = {});

}  // namespace nexus::app::engine::merge

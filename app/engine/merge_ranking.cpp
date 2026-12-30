// /merge's model-and-effort ranking (merge_ranking.h; v1.0.80 src/sync/merge.cpp, adapted to C++17).
#include "app/engine/merge_ranking.h"

#include <algorithm>
#include <cctype>
#include <tuple>

namespace nexus::app::engine::merge {
namespace {

const Ranking kClaudeRanking{{"*haiku*", "*sonnet*", "*opus*", "*fable*"},
                                {"low", "medium", "high", "xhigh", "max"},
                                {"[1m]"},
                                {},
                                {}};
const Ranking kCodexRanking{{"gpt-5*-mini*", "gpt-5*"}, {"minimal", "low", "medium", "high", "xhigh"}, {}, {}, {}};
const Ranking kGrokRanking{{"grok-4*-fast*", "grok-4*"}, {"low", "medium", "high", "xhigh"}, {}, {}, {}};

bool isDefault(std::string_view model) { return model.empty() || model == "default"; }

template <class M>
std::string lookup(const M& map, const std::string& key) {
    const auto it = map.find(key);
    return it == map.end() ? std::string() : it->second;
}

}  // namespace

const Ranking* rankingFor(std::string_view harness) {
    if (harness == "claude") return &kClaudeRanking;
    if (harness == "codex") return &kCodexRanking;
    if (harness == "grok") return &kGrokRanking;
    return nullptr;
}

bool matches(std::string_view pattern, std::string_view text) {
    // Iterative glob with one star at a time: backtrack to the last star.
    std::size_t p = 0, t = 0, star = std::string_view::npos, mark = 0;
    const auto lower = [](char c) { return static_cast<char>(std::tolower(static_cast<unsigned char>(c))); };
    while (t < text.size()) {
        if (p < pattern.size() && pattern[p] != '*' && lower(pattern[p]) == lower(text[t])) {
            ++p;
            ++t;
        } else if (p < pattern.size() && pattern[p] == '*') {
            star = p++;
            mark = t;
        } else if (star != std::string_view::npos) {
            p = star + 1;
            t = ++mark;
        } else {
            return false;
        }
    }
    while (p < pattern.size() && pattern[p] == '*') ++p;
    return p == pattern.size();
}

int family(const Ranking& ranking, std::string_view model) {
    int best = -1;
    std::size_t bestLiteral = 0;
    for (std::size_t i = 0; i < ranking.models.size(); ++i) {
        const std::string& pattern = ranking.models[i];
        if (!matches(pattern, model)) continue;
        const std::size_t literal = static_cast<std::size_t>(std::count_if(pattern.begin(), pattern.end(),
            [](char c) { return c != '*'; }));
        if (best == -1 || literal >= bestLiteral) {
            best = static_cast<int>(i);
            bestLiteral = literal;
        }
    }
    return best;
}

std::vector<unsigned long> version(std::string_view model) {
    model = model.substr(0, model.find('['));
    std::vector<unsigned long> out;
    std::size_t i = 0;
    while (i < model.size()) {
        if (model[i] < '0' || model[i] > '9') {
            ++i;
            continue;
        }
        std::size_t j = i;
        while (j < model.size() && model[j] >= '0' && model[j] <= '9') ++j;
        if (j - i < 8) out.push_back(std::stoul(std::string(model.substr(i, j - i))));
        i = j;
    }
    return out;
}

int effortRank(const Ranking& ranking, std::string_view effort) {
    for (std::size_t i = 0; i < ranking.efforts.size(); ++i)
        if (ranking.efforts[i] == effort) return static_cast<int>(i);
    return -1;
}

Choice highest(std::string_view harness, const std::optional<Ranking>& ranking, const std::vector<Setting>& settings,
               const Catalog& catalog) {
    Choice out;
    const std::string h(harness);
    if (!ranking) {
        out.why = "/merge needs to know which of " + h + "'s models and efforts is highest, and v2 has no ranking for " +
            h + ", so the merge is refused.";
        return out;
    }
    struct Seen {
        std::string label, model, full, effort;
        int fam = -1;
        std::vector<unsigned long> ver;
        int variant = 0;
        int effortRank = -1;
    };
    std::vector<Seen> seen;
    bool anyModel = false, anyEffort = false;
    for (const Setting& s : settings) {
        anyModel = anyModel || !isDefault(s.model);
        anyEffort = anyEffort || !s.effort.empty();
    }
    bool unknownModel = false, unknownEffort = false;
    for (const Setting& s : settings) {
        Seen x;
        x.label = s.label;
        x.model = s.model;
        if (isDefault(x.model)) x.model = !catalog.defaultModel.empty() ? catalog.defaultModel : ranking->defaultModel;
        if (isDefault(x.model)) unknownModel = true;
        if (!isDefault(x.model)) {
            const std::string value = lookup(catalog.values, x.model);
            x.full = lookup(catalog.resolved, x.model);
            if (x.full.empty()) x.full = value.empty() ? x.model : value;
            if (!value.empty() && value.find('[') != std::string::npos && x.full.find('[') == std::string::npos)
                x.full += value.substr(value.find('['));
            x.fam = family(*ranking, x.full);
            if (x.fam < 0) x.fam = family(*ranking, x.model);
            if (x.fam < 0) {
                out.why = "/merge cannot rank the model " + x.model + " of " + s.label + ": v2's ranking for " + h +
                    " does not name it. Set it with /model to one it names, then /merge again.";
                return out;
            }
            x.ver = version(x.full);
            for (std::size_t v = 0; v < ranking->variants.size(); ++v)
                if (x.model.find(ranking->variants[v]) != std::string::npos ||
                    x.full.find(ranking->variants[v]) != std::string::npos)
                    x.variant = static_cast<int>(v) + 1;
        }
        x.effort = s.effort;
        if (x.effort.empty()) {
            x.effort = lookup(catalog.defaultEfforts, x.model);
            if (x.effort.empty()) x.effort = lookup(catalog.defaultEfforts, x.full);
            if (x.effort.empty()) x.effort = ranking->defaultEffort;
        }
        if (x.effort.empty()) unknownEffort = true;
        if (!x.effort.empty()) {
            x.effortRank = effortRank(*ranking, x.effort);
            if (x.effortRank < 0) {
                out.why = "/merge cannot rank the effort " + x.effort + " of " + s.label + ": v2's ranking for " + h +
                    " does not name it. Set it with /effort to one it names, then /merge again.";
                return out;
            }
        }
        seen.push_back(std::move(x));
    }
    const Seen* top = nullptr;
    for (const Seen& x : seen) {
        if (isDefault(x.model)) continue;
        if (top == nullptr) {
            top = &x;
            continue;
        }
        const auto a = std::tie(x.fam, x.ver, x.variant), b = std::tie(top->fam, top->ver, top->variant);
        if (a > b) {
            top = &x;
        } else if (a == b && x.full != top->full && x.model != top->model) {
            out.why = "/merge cannot tell which is higher, " + top->model + " (" + top->label + ") or " + x.model + " (" +
                x.label + "): v2's ranking for " + h + " puts them level. Set one session's model with /model, then "
                "/merge again.";
            return out;
        }
    }
    if (top != nullptr) out.model = top->model;
    if (top != nullptr && unknownModel && anyModel) {
        bool provable = !catalog.order.empty();
        for (const auto& name : catalog.order) {
            const std::string value = lookup(catalog.values, name);
            std::string full = lookup(catalog.resolved, name);
            if (full.empty()) full = value.empty() ? name : value;
            if (!value.empty() && value.find('[') != std::string::npos && full.find('[') == std::string::npos)
                full += value.substr(value.find('['));
            int fam = family(*ranking, full);
            if (fam < 0) fam = family(*ranking, name);
            int variant = 0;
            for (std::size_t v = 0; v < ranking->variants.size(); ++v)
                if (name.find(ranking->variants[v]) != std::string::npos || full.find(ranking->variants[v]) != std::string::npos)
                    variant = static_cast<int>(v) + 1;
            const auto ver = version(full);
            if (fam < 0 || std::tie(fam, ver, variant) > std::tie(top->fam, top->ver, top->variant)) provable = false;
        }
        if (!provable) {
            out.model.clear();
            out.note = "the model stays the harness's default: " + top->model + " (" + top->label + ") is not provably "
                       "at or above every model " + h + "'s default could be";
        }
    }
    int bestEffort = -1;
    for (const Seen& x : seen)
        if (x.effortRank > bestEffort) {
            bestEffort = x.effortRank;
            out.effort = x.effort;
        }
    if (unknownEffort && anyEffort && !out.effort.empty()) {
        int ceiling = -1;
        for (const auto& named : catalog.efforts)
            for (const auto& level : named.second) ceiling = std::max(ceiling, effortRank(*ranking, level));
        if (catalog.efforts.empty()) ceiling = static_cast<int>(ranking->efforts.size()) - 1;
        if (bestEffort < ceiling) {
            out.effort.clear();
            out.note += std::string(out.note.empty() ? "" : "; ") + "the effort stays the harness's default: no session "
                        "names one provably at or above it";
        }
    }
    if (!out.effort.empty() && !out.model.empty()) {
        std::vector<std::string> takes;
        const auto byModel = catalog.efforts.find(out.model);
        if (byModel != catalog.efforts.end()) takes = byModel->second;
        if (takes.empty() && top && catalog.efforts.find(top->full) != catalog.efforts.end())
            takes = catalog.efforts.find(top->full)->second;
        if (!takes.empty() && std::find(takes.begin(), takes.end(), out.effort) == takes.end()) {
            std::string fallen;
            int fallenRank = -1;
            for (const auto& level : takes) {
                const int r = effortRank(*ranking, level);
                if (r >= 0 && r <= bestEffort && r > fallenRank) {
                    fallenRank = r;
                    fallen = level;
                }
            }
            out.effort = fallen;
        }
    }
    out.ok = true;
    return out;
}

}  // namespace nexus::app::engine::merge

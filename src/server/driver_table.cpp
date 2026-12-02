#include "server/driver_table.h"
#include "server/sha256.h"
#include "sync/sessions.h"
#include "pr/json.h"

#include <algorithm>
#include <memory>

namespace nexus::server {

namespace {

std::vector<std::string> words(std::string_view line) {
    std::vector<std::string> out;
    std::size_t at = 0;
    while (at < line.size()) {
        while (at < line.size() && (line[at] == ' ' || line[at] == '\t')) {
            ++at;
        }
        std::size_t end = at;
        while (end < line.size() && line[end] != ' ' && line[end] != '\t') {
            ++end;
        }
        if (end > at) {
            out.emplace_back(line.substr(at, end - at));
        }
        at = end;
    }
    return out;
}

std::string_view tailAfter(std::string_view line, size_t words) {
    for (size_t i = 0; i < words; ++i) {
        line.remove_prefix(line.find_first_not_of(" \t"));
        const auto end = line.find_first_of(" \t");
        if (end == line.npos) return {};
        line.remove_prefix(end);
    }
    const auto start = line.find_first_not_of(" \t");
    return start == line.npos ? std::string_view{} : line.substr(start);
}

std::vector<std::string> commandWords(std::string_view value) {
    if (!value.starts_with('[')) return words(value);
    std::unique_ptr<PrJson, decltype(&prJsonDestroy)> doc(prJsonCreate(), prJsonDestroy);
    if (!doc || !prJsonParse(doc.get(), {value.data(), value.size()}, nullptr) ||
        prJsonKind(doc.get(), 0) != PrJsonKind_Array) return {};
    std::vector<std::string> out;
    for (auto i = prJsonFirst(doc.get(), 0); i != kPrJsonMissing; i = prJsonAfter(doc.get(), 0, i)) {
        if (prJsonKind(doc.get(), i) != PrJsonKind_String) return {};
        const auto v = prJsonString(doc.get(), i);
        std::string word(v.data ? v.data : "", v.size);
        if (word.find('\0') != word.npos) return {};
        out.push_back(std::move(word));
    }
    return out;
}

// `<harness>:<name>`: both parts of lowercase letters, digits and -, neither starting with -.
bool isNamedLine(std::string_view line) {
    const auto colon = line.find(':');
    return colon != line.npos && accounts::isProvider(line.substr(0, colon)) &&
        accounts::isProvider(line.substr(colon + 1));
}

} // namespace

std::string harnessOfLine(std::string_view line) { return std::string(line.substr(0, line.find(':'))); }

std::string chosenLine(const DriverTable& table, const std::string& ai, const std::string& harness) {
    if (harness.empty() || table.choiceProblems.contains(ai)) return {};
    const auto chosen = table.choices.find(ai);
    if (chosen == table.choices.end()) return harness;
    return harnessOfLine(chosen->second) == harness ? chosen->second : std::string();
}

std::string lineProblemsNotice(const DriverTable& table, const std::string& path) {
    if (table.lineProblems.empty()) return {};
    std::string said = path + " has lines that do not read; no AI runs on them:";
    for (const std::string& p : table.lineProblems) said += " " + p + ";";
    said.back() = '.';
    return said;
}

std::string DriverTable::Primary::instance() const {
    return sha256Hex(harness + '\0' + account + '\0' + cwd + '\0' + resume).substr(0, 32);
}

bool DriverTable::Primary::matches(const sync::SessionInfo& info) const {
    return info.aiName == kPrimaryChat && info.account == account && info.harness == harness && info.instance == instance();
}

DriverTable parseDriverTable(std::string_view text, const std::string& home) {
    DriverTable table;
    table.home = home;
    std::string resume;
    std::size_t number = 0;
    std::map<std::string, std::size_t> driverAt;   // each driver line's line number, for a second one
    while (!text.empty()) {
        ++number;
        const std::size_t newline = text.find('\n');
        std::string_view line = text.substr(0, newline);
        text = newline == std::string_view::npos ? std::string_view() : text.substr(newline + 1);
        if (!line.empty() && line.back() == '\r') {
            line.remove_suffix(1);
        }
        std::vector<std::string> w = words(line);
        if (w.empty() || w[0][0] == '#') {
            continue;
        }
        const std::string where = "line " + std::to_string(number) + ": ";
        if (w[0] == kOldAILine) table.oldNames.push_back(where + "`" + std::string(kOldAILine) + "` is `ai` now");
        for (std::size_t i = 1; i < w.size(); ++i) {
            if (w[i] == kOldAIPlaceholder) table.oldNames.push_back(where + "`" + w[i] + "` is `{ai}` now");
            else if (w[i] == kOldAIDriver) table.oldNames.push_back(where + "`" + w[i] + "` is `ai-driver` now");
        }
        if (w[0] == "driver" && w.size() >= 2 && w[1].find(':') != std::string::npos &&
            (w.size() < 3 || !isNamedLine(w[1]))) {
            // Any line that begins `driver <harness>:` and does not read, with a program or without: no AI can choose it
            // (an ai-uses line naming it does not read either), so it refuses no one's start, and never the primary
            // conversation's (DriverTable::lineProblems; driver_table_test namedForms).
            table.lineProblems.push_back(where + "a named driver line is `driver <harness>:<name> <program> "
                "[<argument>...]`, its harness and name of lowercase letters, digits and -; no AI can choose this one "
                "until it reads");
        } else if (w[0] == "driver" && w.size() >= 3) {
            // A second line for a driver is said; the last is used, as it always was.
            if (const auto first = driverAt.find(w[1]); first != driverAt.end())
                table.lineProblems.push_back(where + "a second driver line for " + w[1] + " (the first is line " +
                    std::to_string(first->second) + "); the last is used, so remove one");
            driverAt[w[1]] = number;
            table.drivers[w[1]] = std::vector<std::string>(w.begin() + 2, w.end());
        } else if (w[0] == "ai-uses" && w.size() == 1) {
            table.lineProblems.push_back(where + "an ai-uses line is `ai-uses <ai> <harness>[:<name>]`, and this one "
                "names no AI; complete it or remove it");
        } else if (w[0] == "ai-uses") {
            const std::string& ai = w[1];
            if (const auto first = table.choiceLines.find(ai); first != table.choiceLines.end()) {
                table.choices.erase(ai);
                table.choiceProblems[ai] = where + "a second ai-uses line for " + ai + " (the first is line " +
                    std::to_string(first->second) + "); keep one";
            } else if (w.size() != 3 || (w[2].find(':') != std::string::npos && !isNamedLine(w[2]))) {
                table.choiceProblems[ai] = where + "an ai-uses line is `ai-uses <ai> <harness>[:<name>]`";
            } else {
                table.choices[ai] = w[2];
            }
            table.choiceLines.emplace(ai, number);
        } else if (w[0] == "primary" && w.size() >= 4 && accounts::isProvider(w[1]) && accounts::isName(w[2]) &&
                   accounts::isDir(tailAfter(line, 3)) && !table.primary) {
            table.primary = DriverTable::Primary{w[1], w[2], std::string(tailAfter(line, 3)), {}};
        } else if (w[0] == "primary-resume" && w.size() == 2 && resume.empty()) {
            resume = w[1];
        } else if (w[0] == "primary-driver" || w[0] == "signin") {
            auto command = w.size() >= 3 ? commandWords(tailAfter(line, 2)) : std::vector<std::string>{};
            if (command.empty() || !accounts::isProvider(w[1]) || !command.front().starts_with('/')) {
                table.errors.push_back(where + w[0] + " needs a provider and an absolute program");
            } else {
                (w[0] == "signin" ? table.signins : table.primaryDrivers)[w[1]] = std::move(command);
            }
        } else if (isAILine(w[0]) && (w.size() == 3 || w.size() == 4)) {
            std::string cwd = w.size() == 4 ? w[3] : home;
            if (cwd == "~" || cwd.rfind("~/", 0) == 0) {
                cwd = home + cwd.substr(1);
            }
            if (w[2].find(':') != std::string::npos) {
                // An ai line naming a named driver: that AI's start is refused with the fix, and no other's
                // (choiceProblems); the AI is still there, of the line's harness, in its directory, so check-ais lists
                // it and its directory stays its own (the second cold read, 2026-12-01).
                table.choiceProblems[w[1]] = where + "an ai line names a harness, not a named driver; name the harness "
                    "here and choose its driver with `ai-uses " + w[1] + " " + w[2] + "`";
                table.ais[w[1]] = DriverTable::AI{harnessOfLine(w[2]), cwd};
            } else {
                table.ais[w[1]] = DriverTable::AI{w[2], cwd};
            }
        } else if (w[0] == "driver") {
            table.errors.push_back(where + "a driver line is `driver <harness> <program> [<argument>...]`");
        } else if (isAILine(w[0])) {
            table.errors.push_back(where + "an ai line is `ai <name> <harness> [<directory>]`");
        } else {
            table.errors.push_back(where + "\"" + w[0] + "\" is not `driver`, `signin`, `ai` or `ai-uses`");
        }
    }
    // A choice must name a driver line the file has: never a silent fall back to the harness's own.
    for (auto it = table.choices.begin(); it != table.choices.end();) {
        if (table.drivers.contains(it->second)) {
            ++it;
            continue;
        }
        table.choiceProblems[it->first] = "line " + std::to_string(table.choiceLines.at(it->first)) + ": `ai-uses " +
            it->first + " " + it->second + "` names no driver line; add `driver " + it->second +
            " <program> [<argument>...]` or remove the ai-uses line";
        it = table.choices.erase(it);
    }
    if (table.primary) table.primary->resume = resume;
    return table;
}

std::string oldNamesNotice(const DriverTable& table, const std::string& path) {
    if (table.oldNames.empty()) return {};
    std::string said = path + " uses names from before nexus called its AIs AIs, read for one release; rename them:";
    for (const std::string& n : table.oldNames) said += " " + n + ";";
    said.back() = '.';
    return said;
}

std::string harnessOf(const DriverTable& table, const std::string& name, const std::string& accountHarness) {
    const auto f = table.ais.find(name);
    return f != table.ais.end() ? f->second.harness : accountHarness;
}

ResolvedDriver resolveDriver(const DriverTable& table, const std::string& name, const std::string& path,
                             const std::string& accountHarness) {
    ResolvedDriver r;
    std::string errors;
    for (const std::string& e : table.errors) {
        errors += " " + path + " " + e + ".";
    }
    // The AI's directory is its ai line's whatever its driver, and is given with a problem too: a supervisor made while
    // the AI has none (an adoption, a server start) keeps the directory its driver runs in, so the driver is never
    // ended at its next idle point as moved to no directory (Supervisor::retire), hold and unreported work aside.
    auto f = table.ais.find(name);
    r.cwd = f != table.ais.end() ? f->second.cwd : table.home;
    // The AI's choice of driver line (ai-uses), or its ai line, that does not read refuses this AI's start with the
    // fix, whatever else gives it a harness. It never falls back to the harness's own line.
    if (const auto p = table.choiceProblems.find(name); p != table.choiceProblems.end()) {
        r.problem = name + "'s choice of driver in " + path + " does not read, so the prompt was not sent: " +
            p->second + ". The file is read at each prompt.";
        return r;
    }
    const std::string harness = harnessOf(table, name, accountHarness);
    if (harness.empty()) {
        r.problem = name + " has no driver, so the prompt was not sent. Link an account to " + name + " in ais.json "
            "(its harness is the account's provider), or name its harness with a line `ai " + name +
            " <harness> [<directory>]` in " + path + "; and give that harness a line `driver <harness> <program> "
            "[<argument>...]` there. The file is read at each prompt." + errors;
        return r;
    }
    const std::string line = chosenLine(table, name, harness);
    if (line.empty()) {
        const std::string other = table.choices.at(name);
        r.problem = name + " runs " + harness + ", but `ai-uses " + name + " " + other + "` in " + path +
            " (line " + std::to_string(table.choiceLines.at(name)) + ") chooses a driver of " + harnessOfLine(other) +
            ", so the prompt was not sent. Choose `" + harness + "` or a `" + harness + ":<name>` line, or remove the "
            "ai-uses line; the file is read at each prompt.";
        return r;
    }
    auto d = table.drivers.find(line);
    if (d == table.drivers.end()) {
        r.problem = name + "'s harness, " + harness + ", has no driver, so the prompt was not sent. Add a "
            "line `driver " + harness + " <program> [<argument>...]` to " + path + "; the file is read at "
            "each prompt." + errors;
        return r;
    }
    r.command = d->second;
    for (std::size_t i = 1; i < r.command.size(); ++i) {
        if (r.command[i] == "{ai}" || r.command[i] == kOldAIPlaceholder) r.command[i] = name;
        else if (r.command[i] == "{harness}") r.command[i] = harness;
    }
    r.line = line;
    return r;
}

std::vector<std::string> unknownChoiceAIs(const DriverTable& table, const std::string& path,
                                          const std::function<bool(const std::string&)>& isAI) {
    std::vector<std::string> out;
    for (const auto& [ai, number] : table.choiceLines) {
        if (table.ais.contains(ai) || isAI(ai)) continue;
        out.push_back(path + " line " + std::to_string(number) + ": `ai-uses " + ai + "` names no AI (none in "
                      "ais.json, no `ai " + ai + "` line); fix the name or remove the line");
    }
    return out;
}

} // namespace nexus::server

namespace nexus::server {

accounts::Registry accountsFromDrivers(const DriverTable& table, const std::string& machine) {
    accounts::Registry r;
    std::map<std::string, std::string> accountOf;   // driver line: the account it passes
    for (const auto& [line, command] : table.drivers) {
        const std::string harness = harnessOfLine(line);
        for (std::size_t i = 0; i + 1 < command.size(); ++i) {
            if (command[i] == "--account" && accounts::isName(command[i + 1]) && accounts::isProvider(harness)) {
                accountOf[line] = command[i + 1];
                if (r.account(command[i + 1]) == nullptr) {
                    r.accounts.push_back(accounts::Account{command[i + 1], harness});
                }
            }
        }
    }
    if (table.primary && !r.account(table.primary->account))
        r.accounts.push_back(accounts::Account{table.primary->account, table.primary->harness});
    for (const auto& [name, f] : table.ais) {
        if (!accounts::isName(name)) {
            continue;
        }
        accounts::AI fr{name, {}, {}};
        fr.limit = false;   // it ran unlimited before the field: nothing changes under the person (docs/accounts.md)
        auto a = accountOf.find(chosenLine(table, name, f.harness));   // its chosen line's: none when it does not read
        if (a != accountOf.end() && r.account(a->second)->provider == f.harness) {
            fr.accounts = {a->second};
            fr.preferred = a->second;
        }
        if (accounts::isName(machine) && accounts::isMachine(machine) && accounts::isDir(f.cwd)) {
            fr.instances.push_back(accounts::Instance{machine, machine, f.cwd});
        }
        if (!fr.accounts.empty() || !fr.instances.empty()) {
            r.ais.push_back(std::move(fr));
        }
    }
    return r;
}

namespace {

bool runsRpcDriver(const std::vector<std::string>& words) {
    const auto module = std::find(words.begin(), words.end(), "nexus_rpc.driver");
    if (module == words.end() || module - words.begin() < 3 || module[-1] != "-m" || module[-2] != "-I" ||
        !module[-3].starts_with('/')) return false;
    const auto binary = std::find(module, words.end(), "--binary");
    return binary != words.end() && std::next(binary) != words.end();
}

} // namespace

const std::vector<std::string>* codexUsageLine(const DriverTable& table) {
    const auto own = table.drivers.find("codex");
    if (own != table.drivers.end() && runsRpcDriver(own->second)) return &own->second;
    // An install with only named codex lines (`codex:<name>`) still has a usage lookup: the first, by name, that runs
    // the RPC driver. The map is ordered by name, so the codex: lines are together after "codex".
    for (auto it = table.drivers.lower_bound("codex:"); it != table.drivers.end() && it->first.starts_with("codex:"); ++it)
        if (runsRpcDriver(it->second)) return &it->second;
    return nullptr;
}

} // namespace nexus::server

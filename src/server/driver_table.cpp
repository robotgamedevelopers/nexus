#include "server/driver_table.h"
#include "accounts/product_names.h"
#include "server/sha256.h"
#include "sync/sessions.h"
#include "pr/json.h"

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

} // namespace

std::string DriverTable::Primary::instance() const {
    return sha256Hex(harness + '\0' + account + '\0' + cwd + '\0' + resume).substr(0, 32);
}

std::string DriverTable::Primary::shownName() const {
    if (!name.empty()) return name;
    const std::string_view product = accounts::productName(harness);
    return product.empty() ? harness : std::string(product);
}

sync::SessionInfo DriverTable::Primary::session() const {
    return sync::SessionInfo{std::string(kPrimaryChat), harness, account, {}, {}, instance()};
}

bool DriverTable::Primary::matches(const sync::SessionInfo& info) const {
    return info.aiName == kPrimaryChat && info.account == account && info.harness == harness && info.instance == instance();
}

DriverTable parseDriverTable(std::string_view text, const std::string& home) {
    DriverTable table;
    table.home = home;
    std::string resume;
    std::string name;
    bool admin = false, adminSaid = false;
    std::size_t number = 0;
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
        if (w[0] == "driver" && w.size() >= 3) {
            table.drivers[w[1]] = std::vector<std::string>(w.begin() + 2, w.end());
        } else if (w[0] == "primary" && w.size() >= 4 && accounts::isProvider(w[1]) && accounts::isName(w[2]) &&
                   accounts::isDir(tailAfter(line, 3)) && !table.primary) {
            table.primary = DriverTable::Primary{w[1], w[2], std::string(tailAfter(line, 3)), {}};
        } else if (w[0] == "primary-resume" && w.size() == 2 && resume.empty()) {
            resume = w[1];
        } else if (w[0] == "primary-name" && w.size() == 2 && accounts::isName(w[1]) && name.empty()) {
            name = w[1];
        } else if (w[0] == "primary-name") {
            table.errors.push_back(where + "a primary-name line is `primary-name <name>`, once: 1 to 64 letters, "
                                   "digits, '-', '_' or '.', not starting with '.' or '-'");
        } else if (w[0] == "primary-admin" && w.size() == 1 && !adminSaid) {
            admin = adminSaid = true;
        } else if (w[0] == "primary-admin") {
            table.errors.push_back(where + "a primary-admin line is `primary-admin`, alone and once");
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
            table.ais[w[1]] = DriverTable::AI{w[2], cwd};
        } else if (w[0] == "driver") {
            table.errors.push_back(where + "a driver line is `driver <harness> <program> [<argument>...]`");
        } else if (isAILine(w[0])) {
            table.errors.push_back(where + "an ai line is `ai <name> <harness> [<directory>]`");
        } else {
            table.errors.push_back(where + "\"" + w[0] + "\" is not `driver`, `signin` or `ai`");
        }
    }
    if (table.primary) {
        table.primary->resume = resume;
        table.primary->name = name;
        table.primary->admin = admin;
    }
    return table;
}

bool isAdmin(const DriverTable& table, const accounts::Registry* registry, const sync::SessionInfo& info) {
    if (info.aiName != kPrimaryChat) return accounts::adminFor(registry, info.aiName, info.account);
    if (registry == nullptr || !table.errors.empty() || !table.primary || !table.primary->admin ||
        !table.primary->matches(info)) {
        return false;
    }
    const accounts::Account* a = registry->account(info.account);
    return a != nullptr && a->billing != accounts::Billing::Api;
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
    auto f = table.ais.find(name);
    const std::string harness = harnessOf(table, name, accountHarness);
    if (harness.empty()) {
        r.problem = name + " has no driver, so the prompt was not sent. Link an account to " + name + " in ais.json "
            "(its harness is the account's provider), or name its harness with a line `ai " + name +
            " <harness> [<directory>]` in " + path + "; and give that harness a line `driver <harness> <program> "
            "[<argument>...]` there. The file is read at each prompt." + errors;
        return r;
    }
    auto d = table.drivers.find(harness);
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
    r.cwd = f != table.ais.end() ? f->second.cwd : table.home;
    r.harness = harness;
    return r;
}

void lineWriteDirs(const DriverTable& table, const LineOf& line, std::vector<std::string>* own,
                   std::vector<std::string>* others) {
    auto writeDirs = [](const std::vector<std::string>& words, std::vector<std::string>* out) {
        static const std::string flag = "--write-dir";
        for (std::size_t i = 1; i < words.size(); ++i) {
            if (words[i] == flag && i + 1 < words.size()) {
                out->push_back(words[++i]);
            } else if (words[i].rfind(flag + "=", 0) == 0) {
                out->push_back(words[i].substr(flag.size() + 1));
            }
        }
    };
    for (const bool primary : {false, true}) {
        for (const auto& [harness, words] : primary ? table.primaryDrivers : table.drivers) {
            const bool mine = primary == line.primary && harness == line.harness;
            writeDirs(words, mine ? own : others);
        }
    }
}

} // namespace nexus::server

namespace nexus::server {

accounts::Registry accountsFromDrivers(const DriverTable& table, const std::string& machine) {
    accounts::Registry r;
    std::map<std::string, std::string> accountOf;   // harness: the account its line passes
    for (const auto& [harness, command] : table.drivers) {
        for (std::size_t i = 0; i + 1 < command.size(); ++i) {
            if (command[i] == "--account" && accounts::isName(command[i + 1]) && accounts::isProvider(harness)) {
                accountOf[harness] = command[i + 1];
                if (r.account(command[i + 1]) == nullptr) {
                    accounts::Account a{command[i + 1], harness};
                    a.email = accounts::defaultEmail(harness, a.name);
                    r.accounts.push_back(std::move(a));
                }
            }
        }
    }
    if (table.primary && !r.account(table.primary->account)) {
        accounts::Account a{table.primary->account, table.primary->harness};
        a.email = accounts::defaultEmail(a.provider, a.name);
        r.accounts.push_back(std::move(a));
    }
    for (const auto& [name, f] : table.ais) {
        if (!accounts::isName(name)) {
            continue;
        }
        accounts::AI fr{name, {}, {}};
        fr.limit = false;   // it ran unlimited before the field: nothing changes under the person (docs/accounts.md)
        auto a = accountOf.find(f.harness);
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

} // namespace nexus::server

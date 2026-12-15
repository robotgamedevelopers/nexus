#include "server/home.h"

#include <algorithm>
#include <cctype>
#include <filesystem>
#include <sstream>

#include "accounts/registry.h"
#include "config.h"
#include "launch_mode.h"

namespace nexus::server {

bool serverHome(const char* home, std::string* resolved, std::string* top, std::string* dir, std::string* why) {
    if (home == nullptr || *home == 0) {
        *why = "HOME is not set, so nexus-server has no home (HOME/.nexus/server) and no ~ for the drivers file or the "
            "accounts; start it with HOME set to your home directory";
        return false;
    }
    std::string h = home;
    while (h.size() > 1 && h.back() == '/') {
        h.pop_back();
    }
    *resolved = h;
    *top = (h == "/" ? std::string() : h) + "/.nexus";
    *dir = *top + "/server";
    return true;
}

std::string pushGuardNotice(const std::string& place, const std::function<bool(const std::string& path)>& exists) {
    if (exists(place)) {
        return {};
    }
    return "nexus-server: no push guard is installed at " + place + " (a directory, or a link to one, holding "
        "git-hooks/; docs/security.md, \"The push guard\"): every AI's git runs without it";
}

std::string oldLayoutRefusal(const std::string& top, const std::string& dir,
                             const std::function<bool(const std::string& path)>& exists) {
    if (top.empty()) {
        return {};
    }
    std::string found;
    for (const std::string& path : {top + "/store", top + "/drivers", top + "/config", top + "/server.log",
                                    top + "/server.sock", dir + "/.migrating"}) {
        if (exists(path)) {
            found += (found.empty() ? "" : ", ") + path;
        }
    }
    if (found.empty()) {
        return {};
    }
    return "the old layout from before " + dir + " is still here (" + found + "), and this release no longer moves "
        "it, so nothing was started or changed. Either start nexus 0.2.17 or older once, which moves it into " + dir +
        " (and finishes a cut move), or stop every nexus-server, move store, drivers, config and server.log from " +
        top + " into " + dir + " yourself and delete a server.sock left in " + top + "; then start again";
}

std::string oldLayoutRefusal(const std::string& top, const std::string& dir) {
    return oldLayoutRefusal(top, dir, [](const std::string& path) {
        std::error_code ec;
        return std::filesystem::exists(std::filesystem::symlink_status(path, ec));
    });
}

std::string aiMemoryDir(const std::string& home, const accounts::Registry* registry, const std::string& name) {
    const accounts::AI* ai = registry != nullptr ? registry->aiNamed(name) : nullptr;
    if (ai != nullptr && !ai->memory.empty()) {
        return ai->memory;
    }
    if (home.empty() || home[0] != '/' || !accounts::isName(name)) {
        return {};
    }
    std::string h = home;
    while (h.size() > 1 && h.back() == '/') {
        h.pop_back();
    }
    return (h == "/" ? std::string() : h) + "/" + kAIsUnderHome + "/" + name + "/memory";
}

bool takesMemoryDir(const std::string& harness) {
    return harness == "claude" || harness == "codex" || harness == "grok" || harness == "antigravity" || harness == "muse";
}

bool takesNoMemory(const std::string& harness) {
    return takesMemoryDir(harness);
}

bool takesReadDirs(const std::string& harness) {
    return takesMemoryDir(harness);
}

void addMemory(std::vector<std::string>* command, const std::string& harness, const std::string& home,
               const accounts::Registry* registry, const std::string& name) {
    if (registry == nullptr || registry->memoryOn(name)) {
        addMemoryDir(command, harness, aiMemoryDir(home, registry, name));
        return;
    }
    if (command->empty() || !takesMemoryDir(harness)) {
        return;
    }
    for (std::size_t i = 1; i < command->size(); ++i) {
        if ((*command)[i] == "--no-memory") {
            return;
        }
        if ((*command)[i] == "--memory-dir" && i + 1 < command->size()) {
            command->erase(command->begin() + static_cast<std::ptrdiff_t>(i),
                           command->begin() + static_cast<std::ptrdiff_t>(i) + 2);
            break;
        }
    }
    if (takesNoMemory(harness)) {
        command->push_back("--no-memory");
    }
}

bool takesMaxSubagents(const std::string& harness) {
    return takesMemoryDir(harness);
}

void addMaxSubagents(std::vector<std::string>* command, const std::string& harness, const accounts::Registry* registry,
                     const std::string& name) {
    if (command->empty() || !takesMaxSubagents(harness)) {
        return;
    }
    const std::string n =
        std::to_string(registry != nullptr ? registry->maxSubagents(name) : accounts::kDefaultMaxSubagents);
    for (std::size_t i = 1; i + 1 < command->size(); ++i) {
        if ((*command)[i] == "--max-subagents") {
            (*command)[i + 1] = n;
            return;
        }
    }
    command->insert(command->end(), {"--max-subagents", n});
}

std::string aiHomeRoot(const std::string& home, const accounts::Registry* registry) {
    if (registry != nullptr && !registry->homeRoot.empty()) {
        return registry->homeRoot;
    }
    if (home.empty() || home[0] != '/') {
        return {};
    }
    std::string h = home;
    while (h.size() > 1 && h.back() == '/') {
        h.pop_back();
    }
    return (h == "/" ? std::string() : h) + "/" + kHomeRootUnderHome;
}

std::string aiHomeDir(const std::string& home, const accounts::Registry* registry, const std::string& name) {
    std::string root = aiHomeRoot(home, registry);
    if (root.empty() || !accounts::isName(name)) {
        return {};
    }
    while (root.size() > 1 && root.back() == '/') {
        root.pop_back();
    }
    return (root == "/" ? std::string() : root) + "/" + name;
}

std::string homeRootRefusal(const std::string& root, const std::string& home) {
    auto trim = [](std::string p) {
        while (p.size() > 1 && p.back() == '/') p.pop_back();
        return p;
    };
    const std::string r = trim(root), h = trim(home);
    auto under = [](const std::string& p, const std::string& top) {
        return p == top || top == "/" || p.compare(0, top.size() + 1, top + "/") == 0;
    };
    if (r.empty() || r[0] != '/') {
        return root + " is not an absolute directory";
    }
    if (r == "/" || (!h.empty() && under(h, r))) {
        return root + " is " + (r == h ? "the home directory itself" : "the root or above the home directory");
    }
    if (!h.empty() && under(r, h + "/.nexus")) {
        return root + " is in ~/.nexus, the server's own state, which no AI's home may be in";
    }
    return {};
}

std::vector<std::string> oldHomesGranted(const std::vector<std::string>& oldHomes, std::string_view doneText) {
    std::vector<std::string> done;
    std::size_t at = 0;
    while (at <= doneText.size()) {
        std::size_t end = doneText.find('\n', at);
        if (end == std::string_view::npos) end = doneText.size();
        std::string_view line = doneText.substr(at, end - at);
        while (!line.empty() && std::isspace(static_cast<unsigned char>(line.front()))) line.remove_prefix(1);
        while (!line.empty() && std::isspace(static_cast<unsigned char>(line.back()))) line.remove_suffix(1);
        while (line.size() > 1 && line.back() == '/') line.remove_suffix(1);
        if (!line.empty()) done.emplace_back(line);
        at = end + 1;
    }
    std::vector<std::string> out;
    for (const std::string& d : oldHomes) {
        std::string_view k = d;
        while (k.size() > 1 && k.back() == '/') k.remove_suffix(1);
        if (std::find(done.begin(), done.end(), k) == done.end()) out.push_back(d);
    }
    return out;
}

std::string aiCairnsDir(const accounts::Registry* registry, const std::string& name) {
    const accounts::AI* ai = registry != nullptr ? registry->aiNamed(name) : nullptr;
    return ai != nullptr ? ai->cairns : std::string();
}

std::string cairnSessionName(std::uint64_t id) {
    return "nexus-" + std::to_string(id);
}

void addMemoryDir(std::vector<std::string>* command, const std::string& harness, const std::string& dir) {
    if (command->empty() || !takesMemoryDir(harness) || dir.empty()) {
        return;
    }
    for (std::size_t i = 1; i + 1 < command->size(); ++i) {
        if ((*command)[i] == "--memory-dir") {
            (*command)[i + 1] = dir;
            return;
        }
    }
    command->insert(command->end(), {"--memory-dir", dir});
}

bool readServerConfig(const std::string& text, const std::string& path, ServerSettings* out,
        std::vector<std::string>* warnings, std::string* why) {
    const Config c = parseConfig(text, path, kServerConfigKeys, kServerConfigListKeys);
    *warnings = c.warnings;
    why->clear();
    std::vector<std::string> errors = c.errors;
    *out = ServerSettings{};
    auto machine = c.values.find("machine");
    if (machine != c.values.end()) {
        if (accounts::isMachine(machine->second)) {
            out->machine = machine->second;
        } else {
            errors.push_back(path + ": machine " + machine->second + " is not a host name: 1 to 253 letters, digits, "
                "'-' or '.', not starting with '-' or '.', as an AI's instance names it (docs/accounts.md)");
        }
    }
    auto claude = c.values.find("claude");
    if (claude != c.values.end()) {
        if (!claude->second.empty() && claude->second[0] == '/') {
            out->claude = claude->second;
        } else {
            errors.push_back(path + ": claude " + claude->second + " is not an absolute path to the claude program");
        }
    }
    if (const auto launcher = c.values.find("bus-launcher"); launcher != c.values.end()) {
        const auto& name = launcher->second;
        const std::filesystem::path program(name);
        if (accounts::isDir(name) && program.has_filename() && program.lexically_normal().native() == name) {
            out->busLauncher = name;
        } else {
            errors.push_back(path + ": bus-launcher requires a normalized absolute executable path");
        }
    }
    if (const auto names = c.values.find("bus-names"); names != c.values.end()) {
        if (names->second == "bare" || names->second == "prefixed") {
            out->prefixedBusNames = names->second == "prefixed";
        } else {
            errors.push_back(path + ": bus-names " + names->second + " is neither bare (each AI by its own name on the "
                "message bus) nor prefixed (nexus/<name>)");
        }
    }
    if (const auto every = c.values.find("asked-every"); every != c.values.end()) {
        const std::string& v = every->second;
        if (!v.empty() && v.size() <= 3 && v.find_first_not_of("0123456789") == std::string::npos) {
            out->askedEvery = std::stoull(v);
        } else {
            errors.push_back(path + ": asked-every " + v + " is not a whole number of days (0 for never; docs/house.md)");
        }
    }
    if (const auto mock = c.values.find("mock-provider"); mock != c.values.end()) {
        if (mock->second == "on" || mock->second == "off") {
            out->mockProvider = mock->second == "on";
        } else {
            errors.push_back(path + ": mock-provider " + mock->second + " is neither on (the Mock provider, for testing "
                "nexus itself, is served: docs/mock.md) nor off (the default)");
        }
    }
    if (const auto retire = c.values.find("retire-at-idle"); retire != c.values.end()) {
        std::vector<std::string> harnesses;
        std::istringstream words(retire->second);
        for (std::string w; words >> w;) {
            if (w.empty() || w.size() > 64 || w.find_first_not_of("abcdefghijklmnopqrstuvwxyz0123456789_-") != std::string::npos) {
                errors.push_back(path + ": retire-at-idle " + w + " is not a harness name (lowercase letters, digits, - and _)");
                continue;
            }
            if (w != "none") harnesses.push_back(w);
        }
        out->retireAtIdle = std::move(harnesses);
    }
    if (const auto lines = c.lists.find("dashboard"); lines != c.lists.end()) {
        for (const auto& [number, value] : lines->second) {
            const std::string where = path + " line " + std::to_string(number) + ": ";
            sync::Dashboard d;
            std::string problem;
            if (!sync::parseDashboardLine(value, &d, &problem)) {
                errors.push_back(where + problem);
                continue;
            }
            const bool twice = std::any_of(out->dashboards.begin(), out->dashboards.end(),
                [&](const sync::Dashboard& x) { return x.name == d.name; });
            if (twice) {
                errors.push_back(where + "the dashboard name \"" + d.name + "\" is given twice; give each tab its own");
                continue;
            }
            if (std::any_of(out->dashboards.begin(), out->dashboards.end(),
                            [&](const sync::Dashboard& x) { return x.profileId() == d.profileId(); })) {
                errors.push_back(where + "the dashboard id " + d.profileId() + " is given twice; give each tab its own");
                continue;
            }
            if (out->dashboards.size() == sync::kDashboardsMax) {
                errors.push_back(where + "more than " + std::to_string(sync::kDashboardsMax) + " dashboards");
                continue;
            }
            out->dashboards.push_back(std::move(d));
        }
    }
    for (const std::string& e : errors) {
        *why += (why->empty() ? "" : "; ") + e;
    }
    return errors.empty();
}

std::string serverMachine(const std::string& configured, const std::string& hostName) {
    if (!configured.empty()) {
        return configured;
    }
    const std::string shortName = hostName.substr(0, hostName.find('.'));
    return accounts::isMachine(shortName) ? shortName : std::string();
}

namespace {
bool sameName(const std::string& a, const std::string& b) {
    return !b.empty() && a.size() == b.size() && std::equal(a.begin(), a.end(), b.begin(), [](char x, char y) {
        return std::tolower(static_cast<unsigned char>(x)) == std::tolower(static_cast<unsigned char>(y));
    });
}
} // namespace

bool sameMachine(const std::string& machine, const std::string& self, const std::string& hostName) {
    return sameName(machine, self) || sameName(machine, hostName);
}

std::string accountsDir(const std::string& home) {
    std::string h = home;
    while (!h.empty() && h.back() == '/') {
        h.pop_back();
    }
    return h + "/" + kAccountsUnderHome;
}

std::string helperDirOf(const std::string& self) {
    const std::string::size_type slash = self.rfind('/');
    if (self.empty() || self.front() != '/' || slash == std::string::npos || slash + 1 == self.size()) {
        return std::string();
    }
    // In any case: macOS's disk is case-insensitive by default and a resolved path keeps the case the folders were
    // made with (a build tree that once held nexus.app; CMakeLists.txt renames it, this reads either).
    const std::string tail = kAppProgramTail;
    const auto sameIgnoringCase = [](char a, char b) {
        return std::tolower(static_cast<unsigned char>(a)) == std::tolower(static_cast<unsigned char>(b));
    };
    if (self.size() > tail.size() &&
        std::equal(tail.begin(), tail.end(), self.end() - static_cast<std::ptrdiff_t>(tail.size()), sameIgnoringCase)) {
        return self.substr(0, self.size() - tail.size()) + "/bin";
    }
    return self.substr(0, slash);
}

std::vector<std::string> serverCommand(const std::string& program) {
    return {program, std::string(kServerModeWord)};
}

std::string sandboxBinOf(const std::string& self) {
    const std::string::size_type slash = self.rfind('/');
    if (self.empty() || self.front() != '/' || slash == std::string::npos || slash + 1 == self.size()) {
        return std::string();
    }
    return helperDirOf(self) + "/sandbox";
}

} // namespace nexus::server

#include "android_launch.h"

#include <array>
#include <cstddef>
#include <string_view>

namespace nexus::android {

namespace {

// The options the extras may name, in the order the arguments are given; then the activity's own (NexusActivity.java),
// which give none.
constexpr std::array<std::string_view, 7> kOptions{"state", "lost", "server", "server-command", "ssh-port",
    "orientation", "hide-bars"};

std::string_view withoutDashes(std::string_view key) {
    if (key.size() > 2 && key.substr(0, 2) == "--") key.remove_prefix(2);
    return key;
}

} // namespace

bool argsFromExtras(const std::vector<Extra>& extras, std::vector<std::string>* args, std::string* why) {
    std::array<const Extra*, kOptions.size()> given{};
    for (const Extra& extra : extras) {
        const std::string_view name = withoutDashes(extra.key);
        std::size_t i = 0;
        while (i < kOptions.size() && kOptions[i] != name) ++i;
        if (i == kOptions.size()) {
            *why = "the launch's extra `" + extra.key + "` is not one nexus takes: state, lost, server, "
                "server-command, ssh-port, orientation, hide-bars";
            return false;
        }
        if (given[i] != nullptr) {
            *why = "the launch gives `" + std::string(name) + "` twice (`" + given[i]->key + "` and `" + extra.key + "`)";
            return false;
        }
        given[i] = &extra;
    }
    args->clear();
    for (std::size_t i = 0; i < kOptions.size(); ++i) {
        if (given[i] == nullptr) continue;
        const std::string option = "--" + std::string(kOptions[i]);
        if (kOptions[i] == "orientation" || kOptions[i] == "hide-bars") {
            const bool known = kOptions[i] == "orientation"
                ? given[i]->value == "portrait" || given[i]->value == "landscape"
                : given[i]->value == "navigation" || given[i]->value == "all";
            if (!known) {
                *why = "the launch's extra `" + std::string(kOptions[i]) + "` is " +
                    (kOptions[i] == "orientation" ? "portrait or landscape" : "navigation or all") + ", not `" +
                    given[i]->value + "`";
                return false;
            }
            continue;
        }
        if (kOptions[i] == "lost") {
            if (given[i]->value == "true") {
                args->push_back(option);
            } else if (given[i]->value != "false") {
                *why = "the launch's extra `lost` is a flag (--ez lost true), not `" + given[i]->value + "`";
                return false;
            }
            continue;
        }
        args->push_back(option);
        args->push_back(given[i]->value);
    }
    return true;
}

bool parseLaunchArgs(const std::vector<std::string>& args, LaunchArgs* out, std::string* why) {
    LaunchArgs read;
    bool state = false, server = false, command = false;
    for (std::size_t i = 0; i < args.size(); ++i) {
        const std::string& a = args[i];
        const bool valued = a == "--state" || a == "--server" || a == "--server-command" || a == "--ssh-port";
        if (valued && i + 1 >= args.size()) {
            *why = a + " takes a value";
            return false;
        }
        if (a == "--state") {
            read.state = args[++i];
            state = true;
        } else if (a == "--server") {
            read.server = args[++i];
            server = true;
        } else if (a == "--server-command") {
            read.serverCommand = args[++i];
            command = true;
        } else if (a == "--ssh-port") {
            const std::string& n = args[++i];
            long port = 0;
            bool digits = !n.empty() && n.size() <= 5;
            for (char c : n) {
                digits = digits && c >= '0' && c <= '9';
                if (digits) port = port * 10 + (c - '0');
            }
            if (!digits || port < 1 || port > 65535) {
                *why = "--ssh-port is a port from 1 to 65535, not `" + n + "`";
                return false;
            }
            read.sshPort = int(port);
        } else if (a == "--lost") {
            read.lost = true;
        } else {
            *why = "`" + a + "` is not an option of nexus: [--server USER@HOST] [--server-command WORDS] "
                "[--ssh-port N] | --state FILE [--lost]";
            return false;
        }
    }
    if (read.lost && !state) {
        *why = "--lost needs --state";
        return false;
    }
    if (state && (server || command)) {
        *why = "--state shows a file without --server or --server-command";
        return false;
    }
    if (state && read.state.empty()) {
        *why = "--state takes a file";
        return false;
    }
    *out = read;
    return true;
}

bool appDirs(const char* internalDataPath, const char* externalDataPath, AppDirs* out, std::string* why) {
    if (internalDataPath == nullptr || *internalDataPath == 0) {
        *why = "the system gave the activity no internal data path, so nexus has nowhere to keep its files";
        return false;
    }
    std::string files = internalDataPath;
    if (files.front() != '/') {
        *why = "the activity's internal data path `" + files + "` is not absolute";
        return false;
    }
    while (files.size() > 1 && files.back() == '/') files.pop_back();
    const std::size_t cut = files.find_last_of('/');
    if (cut == 0 || cut == std::string::npos) {
        *why = "the activity's internal data path `" + files + "` has no directory above it for no_backup";
        return false;
    }
    AppDirs dirs;
    dirs.home = files;
    dirs.noBackup = files.substr(0, cut) + "/no_backup";
    if (externalDataPath != nullptr && *externalDataPath != 0) {
        std::string external = externalDataPath;
        while (external.size() > 1 && external.back() == '/') external.pop_back();
        dirs.publicCopy = external + "/nexus-ssh-key.pub";
    }
    *out = dirs;
    return true;
}

} // namespace nexus::android

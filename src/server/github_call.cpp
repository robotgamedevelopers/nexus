#include "server/github_call.h"

#include <algorithm>
#include <cctype>
#include <memory>
#include <string_view>

#include "policy/host.h"
#include "pr/json.h"

namespace nexus::server {
namespace {

PrStringView pr(std::string_view s) { return {s.data(), s.size()}; }

using Writer = std::unique_ptr<PrJsonWriter, decltype(&prJsonWriterDestroy)>;
using Doc = std::unique_ptr<PrJson, decltype(&prJsonDestroy)>;

Writer writer() { return Writer(prJsonWriterCreate(), prJsonWriterDestroy); }

void key(PrJsonWriter* w, const char* name, const std::string& value) {
    prJsonWriterKey(w, pr(name));
    prJsonWriterString(w, pr(value));
}

void strings(PrJsonWriter* w, const char* name, const std::vector<std::string>& values) {
    prJsonWriterKey(w, pr(name));
    prJsonWriterBeginArray(w);
    for (const auto& value : values)
        prJsonWriterString(w, pr(value));
    prJsonWriterEndArray(w);
}

GithubDecision refusal(std::string why) {
    GithubDecision out;
    out.refused = std::move(why);
    return out;
}

bool text(PrJson* d, uint32_t at, std::string& out) {
    if (at == kPrJsonMissing || prJsonKind(d, at) != PrJsonKind_String)
        return false;
    const auto s = prJsonString(d, at);
    out.assign(s.data, s.size);
    return true;
}

bool textList(PrJson* d, uint32_t at, std::vector<std::string>& out) {
    if (at == kPrJsonMissing || prJsonKind(d, at) != PrJsonKind_Array)
        return false;
    for (uint32_t i = 0; i < prJsonCount(d, at); ++i) {
        std::string item;
        if (!text(d, prJsonElement(d, at, i), item))
            return false;
        out.push_back(std::move(item));
    }
    return true;
}

// The policy's answer as a decision. `argsKey` is where the command is ("args" for gh, "argv" for a release, null for
// a git operation); `files` whether a release's files may be named.
GithubDecision answer(policy::Host& host, const std::string& bundle, const char* event, const std::string& context,
    const char* argsKey, bool files) {
    std::string why;
    const std::string said = host.decide(bundle, event, context, why);
    if (!why.empty())
        return refusal(std::string("The GitHub policy failed: ") + why);
    const std::string shape = std::string("The GitHub policy's ") + event + " must answer {\"refused\": <why>} or an "
        "allowed call (policy/rules/server/github.star).";
    Doc doc(prJsonCreate(), prJsonDestroy);
    auto* d = doc.get();
    if (!prJsonParse(d, pr(said), nullptr) || prJsonKind(d, 0) != PrJsonKind_Object)
        return refusal(shape);
    std::string refused;
    if (text(d, prJsonMember(d, 0, pr("refused")), refused))
        return refusal(refused.empty() ? "Refused by the GitHub policy." : refused);
    GithubDecision out;
    if (!text(d, prJsonMember(d, 0, pr("operation")), out.operation))
        return refusal(shape);
    if (argsKey && (!textList(d, prJsonMember(d, 0, pr(argsKey)), out.args) || out.args.empty()))
        return refusal(shape);
    const auto access = prJsonMember(d, 0, pr("access"));
    if (access == kPrJsonMissing || prJsonKind(d, access) != PrJsonKind_Array || prJsonCount(d, access) == 0)
        return refusal(shape);
    for (uint32_t i = 0; i < prJsonCount(d, access); ++i) {
        const auto item = prJsonElement(d, access, i);
        GithubAccess one;
        const auto writes = prJsonMember(d, item, pr("writes"));
        if (prJsonKind(d, item) != PrJsonKind_Object || !text(d, prJsonMember(d, item, pr("repository")), one.repository) ||
            writes == kPrJsonMissing ||
            (prJsonKind(d, writes) != PrJsonKind_True && prJsonKind(d, writes) != PrJsonKind_False))
            return refusal(shape);
        one.writes = prJsonKind(d, writes) == PrJsonKind_True;
        out.access.push_back(std::move(one));
    }
    const auto list = prJsonMember(d, 0, pr("files"));
    if (list != kPrJsonMissing && prJsonKind(d, list) == PrJsonKind_Array && prJsonCount(d, list) > 0) {
        if (!files)
            return refusal(shape);
        for (uint32_t i = 0; i < prJsonCount(d, list); ++i) {
            const auto item = prJsonElement(d, list, i);
            GithubFile file;
            const double index = prJsonNumber(d, prJsonMember(d, item, pr("index")), -1);
            const auto label = prJsonMember(d, item, pr("label"));
            if (prJsonKind(d, item) != PrJsonKind_Object || !text(d, prJsonMember(d, item, pr("path")), file.path) ||
                index < 1 || index >= static_cast<double>(out.args.size()) ||
                index != static_cast<double>(static_cast<std::size_t>(index)))
                return refusal(shape);
            file.index = static_cast<std::size_t>(index);
            file.hasLabel = text(d, label, file.label);
            out.files.push_back(std::move(file));
        }
    }
    // A git operation's host, when the policy names one: the target, each part a string and the port a whole number.
    const auto target = prJsonMember(d, 0, pr("target"));
    if (target != kPrJsonMissing) {
        const double port = prJsonKind(d, target) == PrJsonKind_Object ?
            prJsonNumber(d, prJsonMember(d, target, pr("port")), -1) : -1;
        if (argsKey || files || prJsonKind(d, target) != PrJsonKind_Object ||
            !text(d, prJsonMember(d, 0, pr("host")), out.gitHost) ||
            !text(d, prJsonMember(d, 0, pr("repository")), out.gitRepository) ||
            !text(d, prJsonMember(d, target, pr("address")), out.gitAddress) ||
            !text(d, prJsonMember(d, target, pr("user")), out.gitUser) ||
            !text(d, prJsonMember(d, target, pr("host_key")), out.gitHostKey) || port < 1 || port > 65535 ||
            port != static_cast<double>(static_cast<int>(port)))
            return refusal(shape);
        out.gitPort = static_cast<int>(port);
    }
    out.allowed = true;
    return out;
}

// A host's or a login's name as ssh takes it: never empty, never an option, only letters, digits, '.', '-' and '_'.
bool hostName(const std::string& s) {
    return !s.empty() && s[0] != '-' && s[0] != '.' && s.size() <= 253 && std::all_of(s.begin(), s.end(), [](char c) {
        return std::isalnum(static_cast<unsigned char>(c)) || c == '.' || c == '-' || c == '_';
    });
}

// githubGitRemote and githubGitHost: the policy's answer, and the floor under it.
GithubDecision gitToward(policy::Host& host, const std::string& bundle, GitOperation operation, const char* how,
    const std::string& value, const std::string& repository) {
    Writer w(prJsonWriterCreate(), prJsonWriterDestroy);
    prJsonWriterBeginObject(w.get());
    key(w.get(), "operation", operation == GitOperation::Clone ? "clone" : operation == GitOperation::Fetch ? "fetch"
                                                                                                           : "push");
    key(w.get(), how, value);
    if (!repository.empty())
        key(w.get(), "repository", repository);
    prJsonWriterEndObject(w.get());
    const auto ctx = prJsonWriterText(w.get());
    GithubDecision out = answer(host, bundle, "github_git", std::string(ctx.data, ctx.size), nullptr, false);
    if (!out.allowed)
        return out;
    const bool byHost = std::string_view(how) == "host";
    if (out.gitHost.empty() || !hostName(out.gitHost) || !hostName(out.gitAddress) || !hostName(out.gitUser) ||
        !hostName(out.gitHostKey) || (byHost && out.gitHost != value) || out.access.size() != 1 ||
        out.access[0].repository != out.gitRepository || (byHost && out.gitRepository != repository))
        return refusal("The GitHub policy's github_git must name the git host asked for, its address, user, port and "
                       "pinned key name, and one repository (policy/rules/server/git_hosts.star).");
    // A push always writes, whatever the policy says.
    if (operation == GitOperation::Push)
        out.access[0].writes = true;
    return out;
}

bool plainName(const std::string& name) {
    if (name.empty() || std::isdigit(static_cast<unsigned char>(name[0])))
        return false;
    return std::all_of(name.begin(), name.end(), [](char c) {
        return std::isalnum(static_cast<unsigned char>(c)) || c == '_';
    });
}

bool startsWith(const std::string& s, std::string_view prefix) { return s.compare(0, prefix.size(), prefix) == 0; }

std::string variableName(const std::string& entry) { return entry.substr(0, entry.find('=')); }

} // namespace

bool GithubDecision::writes() const {
    return std::any_of(access.begin(), access.end(), [](const GithubAccess& a) { return a.writes; });
}

GithubDecision githubCall(policy::Host& host, const std::string& bundle, const std::vector<std::string>& args,
    bool home) {
    auto w = writer();
    prJsonWriterBeginObject(w.get());
    strings(w.get(), "args", args);
    prJsonWriterKey(w.get(), pr("home"));
    prJsonWriterBool(w.get(), home);
    prJsonWriterEndObject(w.get());
    const auto ctx = prJsonWriterText(w.get());
    GithubDecision out = answer(host, bundle, "github_call", std::string(ctx.data, ctx.size), "args", true);
    if (!out.allowed)
        return out;
    if (auto why = githubFloor(out.args); !why.empty())
        return refusal(why);
    return out;
}

GithubDecision githubRelease(policy::Host& host, const std::string& bundle, const std::string& repository,
    const std::string& version, const std::string& commit, const std::vector<std::string>& files) {
    auto w = writer();
    prJsonWriterBeginObject(w.get());
    key(w.get(), "repository", repository);
    key(w.get(), "version", version);
    key(w.get(), "commit", commit);
    strings(w.get(), "files", files);
    prJsonWriterEndObject(w.get());
    const auto ctx = prJsonWriterText(w.get());
    GithubDecision out = answer(host, bundle, "github_release", std::string(ctx.data, ctx.size), "argv", false);
    // A release always writes the repository it releases, whatever the policy says.
    if (out.allowed && !std::any_of(out.access.begin(), out.access.end(), [&](const GithubAccess& a) {
            return a.repository == repository && a.writes;
        }))
        out.access.push_back({repository, true});
    return out;
}

GithubDecision githubGit(policy::Host& host, const std::string& bundle, GitOperation operation,
    const std::string& repository) {
    auto w = writer();
    prJsonWriterBeginObject(w.get());
    key(w.get(), "operation", operation == GitOperation::Clone ? "clone" : operation == GitOperation::Fetch ? "fetch"
                                                                                                           : "push");
    key(w.get(), "repository", repository);
    prJsonWriterEndObject(w.get());
    const auto ctx = prJsonWriterText(w.get());
    GithubDecision out = answer(host, bundle, "github_git", std::string(ctx.data, ctx.size), nullptr, false);
    // A push always writes, whatever the policy says.
    if (out.allowed && operation == GitOperation::Push)
        for (auto& a : out.access)
            a.writes = true;
    return out;
}

GithubDecision githubGitRemote(policy::Host& host, const std::string& bundle, GitOperation operation,
    const std::string& remote) {
    return gitToward(host, bundle, operation, "remote", remote, {});
}

GithubDecision githubGitHost(policy::Host& host, const std::string& bundle, GitOperation operation,
    const std::string& gitHost, const std::string& repository) {
    if (repository.empty())
        return refusal("Name the repository as owner/name.");
    return gitToward(host, bundle, operation, "host", gitHost, repository);
}

std::string githubFloor(const std::vector<std::string>& args) {
    if (args.empty())
        return "Give gh's arguments.";
    for (const char* command : {"auth", "config", "extension", "extensions", "ext", "alias"})
        if (args[0] == command)
            return "gh " + args[0] + " never runs for an AI: it reaches the credential.";
    for (std::size_t i = 0; i < args.size(); ++i) {
        const std::string& arg = args[i];
        std::string expression;
        bool jq = false;
        if ((arg == "--jq" || arg == "-q") && i + 1 < args.size()) {
            expression = args[i + 1];
            jq = true;
        } else if (startsWith(arg, "--jq=")) {
            expression = arg.substr(5);
            jq = true;
        } else if (startsWith(arg, "-q") && arg.size() > 2) {
            expression = arg.substr(2);
            jq = true;
        }
        if (!jq)
            continue;
        std::string lowered = expression;
        std::transform(lowered.begin(), lowered.end(), lowered.begin(),
            [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
        if (lowered.find("env") != std::string::npos)
            return "A --jq expression may not read the environment.";
    }
    return {};
}

bool placeFiles(GithubDecision& decision, const std::vector<std::string>& copies, std::string& why) {
    if (copies.size() != decision.files.size()) {
        why = "Each of a release's files needs its copy.";
        return false;
    }
    for (std::size_t i = 0; i < copies.size(); ++i) {
        const auto& file = decision.files[i];
        if (copies[i].empty() || file.index >= decision.args.size()) {
            why = "A release's file has no copy.";
            return false;
        }
        decision.args[file.index] = copies[i] + (file.hasLabel ? "#" + file.label : std::string());
    }
    return true;
}

bool tokenCommand(const TokenSource& source, const std::string& configDir, const std::vector<std::string>& command,
    const std::vector<std::string>& inherited, GithubCommand& out, std::string& why) {
    out = {};
    if (!plainName(source.key)) {
        why = "The token's name in nova-secrets must be a plain variable name.";
        return false;
    }
    if (source.store.empty() || source.novaSecrets.empty()) {
        why = "Name the nova-secrets store the token is in.";
        return false;
    }
    if (configDir.empty() || configDir[0] != '/') {
        why = "gh's config directory must be an absolute path to an empty directory of the call's own.";
        return false;
    }
    if (command.empty() || command[0].empty()) {
        why = "Give the command to run.";
        return false;
    }
    out.argv = {source.novaSecrets, "exec", "--only", source.key, "--store", source.store};
    if (!source.keyFile.empty())
        out.argv.insert(out.argv.end(), {"--key", source.keyFile});
    if (!source.seat.empty())
        out.argv.insert(out.argv.end(), {"--as", source.seat});
    out.argv.push_back("--");
    if (source.key != "GH_TOKEN")
        out.argv.insert(out.argv.end(), {"/bin/sh", "-c",
            "GH_TOKEN=\"$" + source.key + "\"; export GH_TOKEN; unset " + source.key + "; exec \"$@\"", "sh"});
    out.argv.insert(out.argv.end(), command.begin(), command.end());
    for (const auto& entry : inherited) {
        const std::string name = variableName(entry);
        if (entry.find('=') == std::string::npos || startsWith(name, "GH_") || startsWith(name, "GITHUB_") ||
            name == source.key || name == "GH_TOKEN" || name == "XDG_DATA_HOME" ||
            name == "XDG_STATE_HOME" || name == "NO_COLOR" || name == "BROWSER" || name == "EDITOR")
            continue;
        out.env.push_back(entry);
    }
    // gh keeps extensions and state under the XDG data and state directories: the call's own, never the login's.
    out.env.push_back("GH_CONFIG_DIR=" + configDir);
    out.env.push_back("XDG_DATA_HOME=" + configDir);
    out.env.push_back("XDG_STATE_HOME=" + configDir);
    out.env.push_back("GH_PROMPT_DISABLED=1");
    out.env.push_back("GH_BROWSER=false");
    out.env.push_back("BROWSER=/usr/bin/false");
    out.env.push_back("GH_EDITOR=false");
    out.env.push_back("EDITOR=/usr/bin/false");
    out.env.push_back("NO_COLOR=1");
    return true;
}

bool ghCommand(const TokenSource& source, const std::string& configDir, const std::string& gh,
    const GithubDecision& decision, const std::vector<std::string>& inherited, GithubCommand& out, std::string& why) {
    out = {};
    if (!decision.allowed) {
        why = decision.refused.empty() ? "The call was not allowed." : decision.refused;
        return false;
    }
    if (auto floor = githubFloor(decision.args); !floor.empty()) {
        why = floor;
        return false;
    }
    std::vector<std::string> command{gh.empty() ? std::string("gh") : gh};
    command.insert(command.end(), decision.args.begin(), decision.args.end());
    return tokenCommand(source, configDir, command, inherited, out, why);
}

} // namespace nexus::server

// nexus_ssh and git-connect's primitives (server/ssh_call.h): the request's shape, the target's floor, and each call's
// processes as data. Ported from tools/secrets/ssh.go (PRs #479 and #481) and drivers/rpc/nexus_rpc/git_grant.py.

#include "server/ssh_call.h"

#include <string_view>

namespace nexus::server {

namespace {

constexpr std::string_view kNameAFile = "Name a file in your home.";
constexpr std::string_view kOutsideHome = "The file must be in your home, outside its .git.";
// A unix socket's path is at most 104 bytes on macOS (108 on Linux), its NUL included.
constexpr std::size_t kSocketPathLimit = 100;
constexpr const char* kSystemPath = "PATH=/usr/bin:/bin";
constexpr const char* kSsh = "/usr/bin/ssh";
constexpr const char* kScp = "/usr/bin/scp";
constexpr const char* kSshAgent = "/usr/bin/ssh-agent";
constexpr const char* kSshAdd = "/usr/bin/ssh-add";
constexpr const char* kEnv = "/usr/bin/env";

bool alnum(char c) {
    return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9');
}

// ssh.go's sshHostName: ^[A-Za-z0-9][A-Za-z0-9._-]*$
bool sshName(std::string_view s) {
    if (s.empty() || !alnum(s[0])) return false;
    for (char c : s)
        if (!alnum(c) && c != '.' && c != '_' && c != '-') return false;
    return true;
}

// A login name: [a-z_][a-z0-9_.-]{0,31}
bool loginName(std::string_view s) {
    if (s.empty() || s.size() > 32) return false;
    if (!((s[0] >= 'a' && s[0] <= 'z') || s[0] == '_')) return false;
    for (char c : s)
        if (!((c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '_' || c == '.' || c == '-')) return false;
    return true;
}

// An environment variable name: [A-Z_][A-Z0-9_]*
bool variableName(std::string_view s) {
    if (s.empty() || (s[0] >= '0' && s[0] <= '9')) return false;
    for (char c : s)
        if (!((c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '_')) return false;
    return true;
}

bool blank(std::string_view s) {
    for (char c : s)
        if (c != ' ' && c != '\t' && c != '\n' && c != '\r' && c != '\v' && c != '\f') return false;
    return true;
}

bool holds(std::string_view s, char c) { return s.find(c) != std::string_view::npos; }

// A plain absolute path for a file the server names: no NUL, newline or ':' (ssh option values and scp targets), no
// empty, "." or ".." part.
bool plainAbsolute(std::string_view s) {
    if (s.empty() || s[0] != '/' || holds(s, '\0') || holds(s, '\n') || holds(s, ':') || holds(s, ' ')) return false;
    std::size_t start = 1;
    while (start <= s.size()) {
        const auto end = s.find('/', start);
        const auto part = s.substr(start, end == std::string_view::npos ? std::string_view::npos : end - start);
        if (part.empty() || part == "." || part == "..") return s.size() == 1;
        if (end == std::string_view::npos) break;
        start = end + 1;
    }
    return true;
}

bool hasPart(std::string_view path, std::string_view name) {
    std::size_t start = 0;
    while (true) {
        const auto end = path.find('/', start);
        if (path.substr(start, end == std::string_view::npos ? std::string_view::npos : end - start) == name) return true;
        if (end == std::string_view::npos) return false;
        start = end + 1;
    }
}

std::string lastPart(const std::string& path) {
    const auto slash = path.rfind('/');
    return slash == std::string::npos ? path : path.substr(slash + 1);
}

// The checks ssh.go's homeFolder made by name on a copy_from's file: never empty, a folder, ".", ".." or ".git".
std::string homeFileRefusal(const std::string& path) {
    if (path.empty() || path.back() == '/') return std::string(kNameAFile);
    const auto name = lastPart(path);
    if (name.empty() || name == "." || name == ".." || name == ".git") return "Name a file in your home, not a folder.";
    if (hasPart(path, ".git")) return std::string(kOutsideHome);
    return {};
}

// The environment nova-secrets is given: the caller's, with no SSH_* variable and a PATH. The call's agent is named on
// ssh-add's own command line, never in an environment (ssh_call.h).
std::vector<std::string> secretsEnvironment(const SshKey& key) {
    std::vector<std::string> env;
    bool path = false;
    for (const auto& entry : key.environment) {
        if (entry.rfind("SSH_", 0) == 0 || entry.find('=') == std::string::npos) continue;
        if (entry.rfind("PATH=", 0) == 0) path = true;
        env.push_back(entry);
    }
    if (!path) env.emplace_back(kSystemPath);
    return env;
}

// A value nova-secrets takes as a flag's: present, never read as an option, no NUL or newline.
bool flagValue(const std::string& s) { return !s.empty() && s[0] != '-' && !holds(s, '\0') && !holds(s, '\n'); }

// StartAgent, LoadKey and ReadPublicKey, and the plan's socket and public key; or why the folder or key will not do.
bool agentSteps(const SshKey& key, const SshCallFolder& folder, int timeoutSeconds, SshCallPlan& plan,
    std::string& why) {
    if (!plainAbsolute(folder.dir) || folder.dir == "/") {
        why = "The call's folder must be a plain absolute path.";
        return false;
    }
    if (!plainAbsolute(folder.knownHosts) || hasPart(folder.knownHosts, ".ssh")) {
        why = "The known_hosts file must be a plain absolute path outside any .ssh directory.";
        return false;
    }
    if (!variableName(key.name)) {
        why = "The key's name must be an environment variable name.";
        return false;
    }
    if (key.novaSecrets.empty() || key.novaSecrets[0] == '-' || holds(key.novaSecrets, '\0')) {
        why = "The nova-secrets program must be named.";
        return false;
    }
    plan.agentSocket = folder.dir + "/agent.sock";
    plan.publicKey = folder.dir + "/identity.pub";
    if (plan.agentSocket.size() > kSocketPathLimit) {
        why = "The call's folder is too long for the agent's socket.";
        return false;
    }
    for (const auto* flag : {&key.store, &key.keyFile, &key.seat})
        if (!flag->empty() && !flagValue(*flag)) {
            why = "The key's store, key file and seat must be plain values.";
            return false;
        }
    plan.timeoutSeconds = timeoutSeconds;
    const std::string sock = "SSH_AUTH_SOCK=" + plan.agentSocket;
    plan.steps.push_back({SshStep::Kind::StartAgent, {kSshAgent, "-D", "-a", plan.agentSocket}, {kSystemPath}, {}});
    // The value reaches ssh-add on its standard input from printf, a builtin: in no argv and no file. The agent drops
    // it a minute after the call's own limit, if StopAgent never ran. ssh-add finds the agent by SSH_AUTH_SOCK alone:
    // the shell sets it for ssh-add and nothing else, from the call's own socket.
    const std::string timeout = std::to_string((timeoutSeconds == 0 ? kSshTimeoutSeconds : timeoutSeconds) + 60);
    const std::string load = "printf '%s\\n' \"$" + key.name + "\" | SSH_AUTH_SOCK=" + shellQuote(plan.agentSocket) +
        " " + kSshAdd + " -q -t " + timeout + " -";
    std::vector<std::string> exec = {key.novaSecrets, "exec", "--only", key.name};
    if (!key.store.empty()) exec.insert(exec.end(), {"--store", key.store});
    if (!key.keyFile.empty()) exec.insert(exec.end(), {"--key", key.keyFile});
    if (!key.seat.empty()) exec.insert(exec.end(), {"--as", key.seat});
    exec.insert(exec.end(), {"--", "/bin/sh", "-c", load});
    plan.steps.push_back({SshStep::Kind::LoadKey, std::move(exec), secretsEnvironment(key), {}});
    plan.steps.push_back({SshStep::Kind::ReadPublicKey, {kEnv, sock, kSshAdd, "-L"}, {kSystemPath}, plan.publicKey});
    return true;
}

// ssh and scp's environment: no SSH_AUTH_SOCK (IdentityAgent and ForwardAgent name the call's socket), a HOME of the
// call's own folder, so nothing of the login's ~/.ssh is read.
std::vector<std::string> transferEnvironment(const SshCallFolder& folder) {
    return {kSystemPath, "HOME=" + folder.dir};
}

} // namespace

std::string checkSshRequest(const SshRequest& q) {
    for (const auto* field : {&q.action, &q.host, &q.command, &q.path, &q.remote})
        if (holds(*field, '\0')) return "A value holds a NUL byte.";
    if (!sshName(q.host)) return "Name a fleet machine by its ssh name.";
    if (q.timeoutSeconds < 0 || q.timeoutSeconds > kSshMaxTimeoutSeconds)
        return "A call runs at most 61 minutes: give timeout_seconds from 1 to 3660, or none (10 minutes).";
    if (q.action == "run") {
        if (blank(q.command)) return "Give the command to run.";
        return {};
    }
    if (q.sshHere) return "ssh_here is for run only.";
    if (q.remote.empty() || q.remote[0] == '-' || holds(q.remote, '\n')) return "Give the path on the machine.";
    if (q.action == "copy_to") {
        if (q.path.empty()) return std::string(kNameAFile);
        if (hasPart(q.path, ".git")) return std::string(kOutsideHome);
        if (q.path.back() == '/' || lastPart(q.path) == "." || lastPart(q.path) == "..") return std::string(kNameAFile);
        return {};
    }
    if (q.action == "copy_from") return homeFileRefusal(q.path);
    return "The action is run, copy_to or copy_from.";
}

std::string checkSshTarget(const SshTarget& t) {
    if (!sshName(t.host)) return "The target's fleet name cannot be read by ssh.";
    if (!sshName(t.address)) return "The target's address must be a name or an IPv4 address.";
    if (!t.hostKeyAlias.empty() && !sshName(t.hostKeyAlias)) return "The target's host key name cannot be read by ssh.";
    if (!loginName(t.user)) return "The target's user must be a plain login name.";
    return {};
}

std::vector<std::string> sshOptions(const SshTarget& target, const SshCallFolder& folder,
    const std::string& agentSocket, const std::string& publicKey, bool forwardAgent) {
    std::vector<std::string> o = {
        "-F", "/dev/null",
        "-o", "IdentitiesOnly=yes",
        "-o", "IdentityFile=" + publicKey,
        "-o", "IdentityAgent=" + agentSocket,
        "-o", "BatchMode=yes",
        "-o", "StrictHostKeyChecking=yes",
        "-o", "UserKnownHostsFile=" + folder.knownHosts,
        "-o", "GlobalKnownHostsFile=/dev/null",
        "-o", "UpdateHostKeys=no",
        "-o", "ConnectTimeout=" + std::to_string(kSshConnectTimeoutSeconds),
        "-o", "ClearAllForwardings=yes",
        // Never `yes`: that forwards whatever SSH_AUTH_SOCK names. The call's own socket, or nothing.
        "-o", forwardAgent ? "ForwardAgent=" + agentSocket : std::string("ForwardAgent=no"),
        "-o", "ForwardX11=no",
        "-o", "PermitLocalCommand=no",
        "-o", "ControlMaster=no",
        "-o", "ControlPath=none",
        "-o", "User=" + target.user,
    };
    if (!target.hostKeyAlias.empty()) {
        o.push_back("-o");
        o.push_back("HostKeyAlias=" + target.hostKeyAlias);
    }
    return o;
}

namespace {

SshCallPlan callPlan(const SshRequest& request, const SshTarget& target, const SshKey& key,
    const SshCallFolder& folder, bool forwardAgent, std::string& why) {
    why = checkSshRequest(request);
    if (why.empty()) why = checkSshTarget(target);
    if (!why.empty()) return {};
    SshCallPlan plan;
    const int timeout = request.timeoutSeconds == 0 ? kSshTimeoutSeconds : request.timeoutSeconds;
    if (!agentSteps(key, folder, timeout, plan, why)) return {};
    const auto options = sshOptions(target, folder, plan.agentSocket, plan.publicKey, forwardAgent);
    SshStep transfer{SshStep::Kind::Transfer, {}, transferEnvironment(folder), {}};
    if (request.action == "run") {
        transfer.argv = {kSsh};
        transfer.argv.insert(transfer.argv.end(), options.begin(), options.end());
        transfer.argv.insert(transfer.argv.end(), {"--", target.address,
            request.sshHere ? sshHereCommand(target.host, request.command) : request.command});
    } else {
        transfer.argv = {kScp, "-q"};
        transfer.argv.insert(transfer.argv.end(), options.begin(), options.end());
        transfer.argv.push_back("--");
        if (request.action == "copy_to") {
            plan.stageFrom = request.path;
            plan.staged = folder.dir + "/out/" + lastPart(request.path);
            transfer.argv.insert(transfer.argv.end(), {plan.staged, target.address + ":" + request.remote});
        } else {
            plan.incoming = folder.dir + "/incoming";
            plan.deliverTo = request.path;
            transfer.argv.insert(transfer.argv.end(), {target.address + ":" + request.remote, plan.incoming});
        }
    }
    plan.steps.push_back(std::move(transfer));
    plan.steps.push_back({SshStep::Kind::StopAgent, {}, {}, {}});
    return plan;
}

} // namespace

SshCallPlan sshCallPlan(const SshRequest& request, const SshTarget& target, const SshKey& key,
    const SshCallFolder& folder, std::string& why) {
    return callPlan(request, target, key, folder, false, why);
}

SshCaller aiSshCaller(const std::string& ai, const std::string& unixUser) {
    return {ai, unixUser.empty() ? ai : unixUser};
}

std::string aiSshKeyName(const std::string& ai) {
    if (ai.empty() || ai.size() > 64 || !((ai[0] >= 'a' && ai[0] <= 'z') || (ai[0] >= '0' && ai[0] <= '9')))
        return {};
    std::string name = "ID_";
    for (char c : ai) {
        if (c >= 'a' && c <= 'z') name += static_cast<char>(c - 'a' + 'A');
        else if ((c >= '0' && c <= '9') || c == '_') name += c;
        else if (c == '-') name += '_';
        else return {};
    }
    return name;
}

std::string aiLoginRefusal(const std::string& login, const std::string& person) {
    if (!loginName(login)) return "The AI's login on the host must be a plain login name.";
    for (const char* refused : kRefusedLogins)
        if (login == refused) return "nexus_ssh never logs in as " + login + ": an AI logs in as itself.";
    if (login == person) return "nexus_ssh never logs in as the person (" + login + "): an AI logs in as itself.";
    return {};
}

SshCallPlan aiSshCallPlan(const SshRequest& request, const SshCaller& caller, const std::string& person,
    const SshTarget& target, const SshKey& key, const SshCallFolder& folder, std::string& why) {
    SshKey own = key;
    own.name = aiSshKeyName(caller.ai);
    if (own.name.empty()) {
        why = "The calling AI has no name its key can be named by.";
        return {};
    }
    why = aiLoginRefusal(caller.login, person);
    if (!why.empty()) return {};
    SshTarget as = target;
    as.user = caller.login;
    return callPlan(request, as, own, folder, true, why);
}

const char* const kSshHereShim = R"(#!/bin/sh
here=$NEXUS_SSH_HERE
while [ $# -gt 0 ]; do
  case $1 in
    --) shift; break ;;
    -[BbcDEeFIiJLlmOoPpQRSWw]) shift 2 ;;
    -*) shift ;;
    *) break ;;
  esac
done
dest=${1-}
[ -n "$dest" ] && shift
name=${dest#*@}
if [ "$name" != "$here" ] && [ "${name%%.*}" != "$here" ]; then
  echo "ssh: inside nexus_ssh run with ssh_here, ssh reaches only $here itself; reach ${name:-another machine} with nexus_ssh" >&2
  exit 255
fi
if [ $# -eq 0 ]; then
  echo "ssh: inside nexus_ssh run with ssh_here, ssh runs a command, never a login shell" >&2
  exit 255
fi
exec /bin/sh -c "$*"
)";

const char* const kSshHereWrap = R"(d=$(mktemp -d) || exit 255
trap 'rm -rf "$d"' EXIT
printf '%s' "$3" > "$d/ssh" && chmod 700 "$d/ssh" || exit 255
PATH="$d:$PATH" NEXUS_SSH_HERE="$1"
export PATH NEXUS_SSH_HERE
/bin/sh -c "$2")";

std::string shellQuote(const std::string& text) {
    std::string out = "'";
    for (char c : text) {
        if (c == '\'') out += "'\\''";
        else out += c;
    }
    return out + "'";
}

std::string sshHereCommand(const std::string& host, const std::string& command) {
    return "/bin/sh -c " + shellQuote(kSshHereWrap) + " nexus-ssh-here " + shellQuote(host) + " " +
        shellQuote(command) + " " + shellQuote(kSshHereShim);
}

std::string gitRepository(const std::string& asked, std::string& why) {
    std::string name = asked;
    if (!name.empty() && name.back() == '/') name.pop_back();
    if (name.size() >= 4 && name.compare(name.size() - 4, 4, ".git") == 0) name.resize(name.size() - 4);
    // git_grant.py's REPOSITORY: [A-Za-z0-9][A-Za-z0-9_-]*/[A-Za-z0-9_.-]+, and no "..".
    const auto slash = name.find('/');
    bool ok = slash != std::string::npos && slash > 0 && slash + 1 < name.size() && name.size() <= 512 &&
        alnum(name[0]) && name.find("..") == std::string::npos;
    for (std::size_t i = 0; ok && i < name.size(); ++i) {
        const char c = name[i];
        if (i == slash) continue;
        ok = alnum(c) || c == '_' || c == '-' || (i > slash && c == '.');
    }
    if (!ok) {
        why = "Invalid GitHub repository.";
        return {};
    }
    return name;
}

SshTarget gitHubTarget() { return {"github.com", "github.com", "git", "github.com"}; }

SshCallPlan gitConnectPlan(const std::string& repository, const std::string& service, const SshKey& key,
    const SshCallFolder& folder, std::string& why) {
    why.clear();
    if (service != kGitUploadPack && service != kGitReceivePack) {
        why = "Unknown Git service.";
        return {};
    }
    const auto name = gitRepository(repository, why);
    if (!why.empty()) return {};
    SshCallPlan plan;
    if (!agentSteps(key, folder, kSshTimeoutSeconds, plan, why)) return {};
    plan.write = service == kGitReceivePack;
    // A Git stream runs as long as the AI's git does; the key is needed only to authenticate, at its start.
    plan.timeoutSeconds = 0;
    const auto target = gitHubTarget();
    const auto options = sshOptions(target, folder, plan.agentSocket, plan.publicKey);
    SshStep transfer{SshStep::Kind::Transfer, {kSsh, "-T"}, transferEnvironment(folder), {}};
    transfer.argv.insert(transfer.argv.end(), options.begin(), options.end());
    transfer.argv.insert(transfer.argv.end(), {"-p", "22", "--", target.address, service + " '" + name + ".git'"});
    plan.steps.push_back(std::move(transfer));
    plan.steps.push_back({SshStep::Kind::StopAgent, {}, {}, {}});
    return plan;
}

} // namespace nexus::server

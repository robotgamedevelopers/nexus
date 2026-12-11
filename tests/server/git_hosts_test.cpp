// git-connect toward a second git host (docs/policy.md "Git hosts"): the closed list of git hosts
// (policy/rules/server/git_hosts.star), read through the server's own calls (githubGitRemote and githubGitHost in
// src/server/github_call.h, decideCredential's "git" in src/server/credentials.h), and the plan for a target of it
// (gitConnectPlan in src/server/ssh_call.h).
//
// Logic only: no process is run, no socket opened, no clock read, no network. The one file written is the policy
// bundle of each group, in the test's own working directory: the packaged rules with a config.json that names the
// second host (tests/server/git_hosts_bundle.h), as a server whose profile names it runs them. The remotes and the
// lists that must be refused are the shared cases (tests/policy/git_host_cases.json), which the launcher's reader
// answers too (policy/test_policy.py).
//
//   git_hosts_test            runs every group
//   git_hosts_test <group>    runs one

#include <cstdio>
#include <functional>
#include <map>
#include <memory>
#include <string>
#include <vector>

#include "git_hosts_bundle.h"
#include "policy/host.h"
#include "pr/json.h"
#include "server/credentials.h"
#include "server/github_call.h"
#include "server/ssh_call.h"

namespace {

using namespace nexus::server;

int failures = 0;

void check(bool ok, const std::string& what, const std::string& detail = {}) {
    if (ok) return;
    std::fprintf(stderr, "FAILED: %s%s%s\n", what.c_str(), detail.empty() ? "" : ": ", detail.c_str());
    ++failures;
}

bool has(const std::string& s, const std::string& part) { return s.find(part) != std::string::npos; }

const char* const kNoBundle = "no-such-bundle.json";
const std::string kMas = "git-mas.tailbd3740.ts.net";

// The policy host: main's own, gone before the process's thread-local storage is.
nexus::policy::Host* theHost = nullptr;
nexus::policy::Host& host() { return *theHost; }

// --- the shared cases -----------------------------------------------------------------------------------------------

struct Remote {
    std::string remote, host, repository, refused;
};

struct Cases {
    std::string gitHosts;
    std::vector<Remote> remotes;
    std::vector<std::string> bad;
    std::string error;
};

Cases readCases() {
    Cases out;
    const std::string text = nexus::test::slurp(NEXUS_GIT_HOST_CASES);
    std::unique_ptr<PrJson, decltype(&prJsonDestroy)> doc(prJsonCreate(), prJsonDestroy);
    auto* d = doc.get();
    if (!d || !prJsonParse(d, PrStringView{text.data(), text.size()}, nullptr)) {
        out.error = std::string("cannot read ") + NEXUS_GIT_HOST_CASES;
        return out;
    }
    const auto str = [&](PrJsonValueIndex at, const char* name) {
        const auto v = prJsonMember(d, at, PrStringView{name, std::char_traits<char>::length(name)});
        if (v == kPrJsonMissing || prJsonKind(d, v) != PrJsonKind_String) return std::string();
        const auto s = prJsonString(d, v);
        return std::string(s.data, s.size);
    };
    out.gitHosts = str(0, "git_hosts");
    const auto remotes = prJsonMember(d, 0, PrStringView{"remotes", 7});
    for (auto i = prJsonFirst(d, remotes); i != kPrJsonMissing; i = prJsonAfter(d, remotes, i))
        out.remotes.push_back({str(i, "remote"), str(i, "host"), str(i, "repository"), str(i, "refused")});
    const auto bad = prJsonMember(d, 0, PrStringView{"bad_git_hosts", 13});
    for (auto i = prJsonFirst(d, bad); i != kPrJsonMissing; i = prJsonAfter(d, bad, i)) {
        const auto s = prJsonString(d, i);
        out.bad.emplace_back(s.data, s.size);
    }
    if (out.gitHosts.empty() || out.remotes.empty() || out.bad.empty()) out.error = "the cases hold no list or no case";
    return out;
}

// The bundle of the cases' own list, written once.
const std::string& bundle() {
    static const std::string path = [] {
        const Cases c = readCases();
        check(c.error.empty(), "the cases read", c.error);
        const std::string p = "git-hosts.bundle.json";
        check(nexus::test::writeGitHostsBundle(NEXUS_POLICY_RULES, p, c.gitHosts).empty(), "the bundle is written");
        return p;
    }();
    return path;
}

// --- the plan -------------------------------------------------------------------------------------------------------

const SshKey kKey{"/opt/nova/bin/nova-secrets", "ROWAN_GIT_MAS_SSH_KEY",
    {"NOVA_SECRETS_STORE=/srv/secrets/store", "SSH_AUTH_SOCK=/login/agent"}};
const SshCallFolder kFolder{"/var/tmp/nexus-git-1", "/var/tmp/nexus-git/known_hosts"};

const SshStep* transfer(const SshCallPlan& p) {
    for (const auto& s : p.steps)
        if (s.kind == SshStep::Kind::Transfer) return &s;
    return nullptr;
}

std::vector<std::string> argvFor(const SshTarget& t, const std::string& port, const std::string& command) {
    std::vector<std::string> argv = {"/usr/bin/ssh", "-T"};
    const auto o = sshOptions(t, kFolder, std::string(kFolder.dir) + "/agent.sock", std::string(kFolder.dir) + "/identity.pub");
    argv.insert(argv.end(), o.begin(), o.end());
    argv.insert(argv.end(), {"-p", port, "--", t.address, command});
    return argv;
}

bool samePlan(const SshCallPlan& a, const SshCallPlan& b) {
    if (a.steps.size() != b.steps.size() || a.agentSocket != b.agentSocket || a.publicKey != b.publicKey ||
        a.timeoutSeconds != b.timeoutSeconds || a.write != b.write)
        return false;
    for (std::size_t i = 0; i < a.steps.size(); ++i)
        if (a.steps[i].kind != b.steps[i].kind || a.steps[i].argv != b.steps[i].argv ||
            a.steps[i].environment != b.steps[i].environment || a.steps[i].output != b.steps[i].output)
            return false;
    return true;
}

void plan() {
    std::string why;
    // github.com plans exactly as it did when it was the only host: the same steps, argv for argv, and the call that
    // names the target and the port gives the same plan.
    const auto old = gitConnectPlan("robotgamedevelopers/nexus.git", kGitUploadPack, kKey, kFolder, why);
    check(why.empty() && old.steps.size() == 5, "github.com plans", why);
    const SshTarget hub = gitHubTarget();
    check(hub.host == "github.com" && hub.address == "github.com" && hub.user == "git" && hub.hostKeyAlias == "github.com",
        "github.com's target is what it was");
    if (const auto* t = transfer(old)) {
        check(t->argv == argvFor(hub, "22", "git-upload-pack 'robotgamedevelopers/nexus.git'"), "github.com's ssh, argv for argv");
        const std::vector<std::string> tail = {"-o", "User=git", "-o", "HostKeyAlias=github.com", "-p", "22", "--",
            "github.com", "git-upload-pack 'robotgamedevelopers/nexus.git'"};
        check(t->argv.size() > tail.size() && std::vector<std::string>(t->argv.end() - static_cast<long>(tail.size()), t->argv.end()) == tail,
            "github.com's ssh ends as it always did");
    } else {
        check(false, "github.com's plan has a transfer");
    }
    for (const char* service : {kGitUploadPack, kGitReceivePack}) {
        const auto a = gitConnectPlan("o/r", service, kKey, kFolder, why);
        const auto b = gitConnectPlan(gitHubTarget(), kGitHubPort, "o/r", service, kKey, kFolder, why);
        check(why.empty() && samePlan(a, b), std::string("the target-taking plan for github.com is the old one: ") + service);
    }

    // A second host: its own address, user, port and pinned key name, the same closed set of options, the same two
    // services, the key the call was given and no other.
    const SshTarget mas{kMas, kMas, "git", kMas};
    auto p = gitConnectPlan(mas, 22, "mas-bandwidth/rowan.git", kGitReceivePack, kKey, kFolder, why);
    check(why.empty() && p.write && p.timeoutSeconds == 0 && p.steps.size() == 5, "git-mas plans", why);
    if (const auto* t = transfer(p)) {
        check(t->argv == argvFor(mas, "22", "git-receive-pack 'mas-bandwidth/rowan.git'"), "git-mas's ssh, argv for argv");
        bool pinned = false, strict = false, only = false, noConfig = false;
        for (std::size_t i = 0; i + 1 < t->argv.size(); ++i) {
            pinned = pinned || (t->argv[i] == "-o" && t->argv[i + 1] == "HostKeyAlias=" + kMas);
            strict = strict || (t->argv[i] == "-o" && t->argv[i + 1] == "StrictHostKeyChecking=yes");
            only = only || (t->argv[i] == "-o" && t->argv[i + 1] == "IdentitiesOnly=yes");
            noConfig = noConfig || (t->argv[i] == "-F" && t->argv[i + 1] == "/dev/null");
        }
        check(pinned && strict && only && noConfig, "git-mas's key is pinned by name, checked strictly, on the call's one key");
        for (const auto& a : t->argv) check(!has(a, "github.com"), "nothing of git-mas's ssh names github.com", a);
    } else {
        check(false, "git-mas's plan has a transfer");
    }
    for (const auto& s : p.steps)
        if (s.kind == SshStep::Kind::LoadKey)
            check(s.argv.size() > 3 && s.argv[2] == "--only" && s.argv[3] == "ROWAN_GIT_MAS_SSH_KEY", "the key loaded is the one named");
    const SshTarget alt{"git.alt.example", "git.alt.example", "forge", "git-alt"};
    p = gitConnectPlan(alt, 2222, "team/tool.kit", kGitUploadPack, kKey, kFolder, why);
    check(why.empty() && transfer(p) && transfer(p)->argv == argvFor(alt, "2222", "git-upload-pack 'team/tool.kit.git'"),
        "another port and user", why);

    // What ssh cannot take is refused, whatever names it: an option in place of a name, no pinned key, a bad port.
    const std::vector<std::pair<SshTarget, int>> bad = {
        {{kMas, "-oProxyCommand=id", "git", kMas}, 22}, {{kMas, kMas, "-oProxyCommand=id", kMas}, 22},
        {{kMas, kMas, "git", "-oProxyCommand=id"}, 22}, {{kMas, kMas, "git", ""}, 22},
        {{kMas, kMas, "git", kMas}, 0},                 {{kMas, kMas, "git", kMas}, 65536},
        {{kMas, "git@" + kMas, "git", kMas}, 22},       {{kMas, kMas + " -oProxyCommand=id", "git", kMas}, 22},
    };
    for (const auto& [target, port] : bad) {
        p = gitConnectPlan(target, port, "o/r", kGitUploadPack, kKey, kFolder, why);
        check(p.steps.empty() && !why.empty(), "a target ssh cannot take is refused: " + target.address + " " + target.user);
    }
    p = gitConnectPlan(mas, 22, "o/r", "git-upload-archive", kKey, kFolder, why);
    check(p.steps.empty() && why == "Unknown Git service.", "only Git's two services", why);
    p = gitConnectPlan(mas, 22, "o/../r", kGitUploadPack, kKey, kFolder, why);
    check(p.steps.empty() && !why.empty(), "only a repository");
}

// --- the closed list, through the server's call -----------------------------------------------------------------------

void remotes() {
    const Cases c = readCases();
    check(c.error.empty(), "the cases read", c.error);
    int answered = 0, refused = 0;
    for (const auto& r : c.remotes) {
        const auto d = githubGitRemote(host(), bundle(), GitOperation::Fetch, r.remote);
        if (!r.refused.empty()) {
            ++refused;
            check(!d.allowed && has(d.refused, r.refused) && d.gitHost.empty(), "refused: " + r.remote, d.refused);
            continue;
        }
        ++answered;
        check(d.allowed && d.gitHost == r.host && d.gitRepository == r.repository && d.access.size() == 1 &&
                  d.access[0].repository == r.repository && !d.writes() && d.operation == "git fetch",
            "answered: " + r.remote, d.refused);
        // With no list configured (a new install), only github.com answers: nothing else is reachable.
        const auto bare = githubGitRemote(host(), kNoBundle, GitOperation::Fetch, r.remote);
        check(bare.allowed == (r.host == "github.com"), "with no git_hosts only github.com answers: " + r.remote, bare.refused);
    }
    check(answered >= 8 && refused >= 8, "the cases cover both");

    const auto mas = githubGitRemote(host(), bundle(), GitOperation::Push, "git@" + kMas + ":mas-bandwidth/rowan.git");
    check(mas.allowed && mas.writes() && mas.operation == "git push" && mas.gitAddress == kMas && mas.gitUser == "git" &&
              mas.gitPort == 22 && mas.gitHostKey == kMas,
        "git-mas's target is the list's", mas.refused);
    const auto alt = githubGitRemote(host(), bundle(), GitOperation::Clone, "ssh://forge@git.alt.example:2222/team/tool.kit");
    check(alt.allowed && !alt.writes() && alt.gitUser == "forge" && alt.gitPort == 2222 && alt.gitHostKey == "git-alt",
        "another host's own user, port and key name", alt.refused);
    const auto hub = githubGitRemote(host(), bundle(), GitOperation::Fetch, "https://github.com/o/r");
    check(hub.allowed && hub.gitAddress == "github.com" && hub.gitUser == "git" && hub.gitPort == 22 &&
              hub.gitHostKey == "github.com",
        "github.com's target by remote is the built-in one", hub.refused);
}

void by_host() {
    // github.com with no host named: the answer it always gave, and no target (the caller reaches gitHubTarget()).
    for (const char* b : {kNoBundle, bundle().c_str()}) {
        const auto clone = githubGit(host(), b, GitOperation::Clone, "o/r");
        check(clone.allowed && clone.args.empty() && clone.access.size() == 1 && clone.access[0].repository == "o/r" &&
                  !clone.writes() && clone.operation == "git clone" && clone.gitHost.empty() && clone.gitPort == 0,
            "github.com with no host named answers as it did", clone.refused);
        const auto push = githubGit(host(), b, GitOperation::Push, "o/r");
        check(push.allowed && push.writes() && push.operation == "git push" && push.gitHost.empty(), "and a push writes");
        check(!githubGit(host(), b, GitOperation::Push, "o/r/x").allowed, "one repository");
    }
    // The same gate per repository on the second host: the same operations, the same access, a push writes.
    const auto fetch = githubGitHost(host(), bundle(), GitOperation::Fetch, kMas, "mas-bandwidth/rowan");
    check(fetch.allowed && !fetch.writes() && fetch.operation == "git fetch" && fetch.access.size() == 1 &&
              fetch.access[0].repository == "mas-bandwidth/rowan" && fetch.gitHost == kMas,
        "fetch on git-mas reads", fetch.refused);
    const auto push = githubGitHost(host(), bundle(), GitOperation::Push, kMas, "mas-bandwidth/rowan");
    check(push.allowed && push.writes() && push.operation == "git push", "push on git-mas writes", push.refused);
    check(!githubGitHost(host(), bundle(), GitOperation::Push, kMas, "mas-bandwidth/rowan/x").allowed, "one repository there too");
    check(!githubGitHost(host(), bundle(), GitOperation::Push, kMas, "").allowed, "a repository is named");
    // A host that is not on the list is refused, however it is spelled and whatever is configured.
    for (const char* unknown : {"git-mas.example.net", "gitlab.com", "100.64.0.9", "localhost", "GITHUB.COM",
             "github.com.", "git-mas.tailbd3740.ts.net.", "-oProxyCommand=id", "", "github.com/x", "a b"}) {
        for (const char* b : {kNoBundle, bundle().c_str()}) {
            const auto d = githubGitHost(host(), b, GitOperation::Fetch, unknown, "o/r");
            check(!d.allowed && d.gitHost.empty(), std::string("an unknown host is refused: ") + unknown);
        }
    }
    // And the second host itself is unknown to a server whose configuration does not name it.
    const auto bare = githubGitHost(host(), kNoBundle, GitOperation::Fetch, kMas, "mas-bandwidth/rowan");
    check(!bare.allowed && has(bare.refused, "is not a git host this server reaches"), "git-mas is not built in", bare.refused);
}

void bad_lists() {
    const Cases c = readCases();
    int n = 0;
    for (const auto& list : c.bad) {
        const std::string p = "git-hosts-bad-" + std::to_string(n++) + ".bundle.json";
        check(nexus::test::writeGitHostsBundle(NEXUS_POLICY_RULES, p, list).empty(), "a bad list's bundle is written");
        const auto mas = githubGitRemote(host(), p, GitOperation::Fetch, "git@" + kMas + ":mas-bandwidth/rowan.git");
        check(!mas.allowed, "a list that does not read answers no configured host: " + list, mas.refused);
        const auto hub = githubGitRemote(host(), p, GitOperation::Fetch, "https://github.com/o/r");
        check(hub.allowed && hub.gitUser == "git" && hub.gitPort == 22 && hub.gitHostKey == "github.com",
            "and github.com still answers as built in: " + list, hub.refused);
        std::remove(p.c_str());
    }
    check(n >= 8, "the bad lists are tried");
}

// --- the identity ---------------------------------------------------------------------------------------------------

CredentialAnswer git(const std::string& file, const std::string& ai, bool admin, const std::string& gitHost,
    const std::string& repository, bool write, const char* b = nullptr) {
    return decideCredential(host(), b ? b : bundle(), CredentialAsk{"git", ai, admin, repository, write, gitHost}, file, true);
}

std::string said(const CredentialAnswer& a) { return a.outcome + " " + a.name + " " + a.why; }

const char* const kFile = R"({
  "identities": {
    "rowan-mas": {"secret": "ROWAN_GIT_MAS_SSH_KEY", "user": "git", "hosts": ["git-mas.tailbd3740.ts.net"]},
    "emma-mas": {"secret": "EMMA_GIT_MAS_SSH_KEY", "user": "git", "hosts": ["git-mas.tailbd3740.ts.net"]},
    "house-mas": {"secret": "HOUSE_GIT_MAS_SSH_KEY", "user": "git", "hosts": ["git-mas.tailbd3740.ts.net", "github.com"]},
    "pair-mas": {"secret": "PAIR_GIT_MAS_SSH_KEY", "user": "git", "hosts": ["git-mas.tailbd3740.ts.net"]},
    "rowan-hub": {"secret": "ROWAN_GITHUB_SSH_KEY", "user": "git", "hosts": ["github.com"]},
    "fleet": {"secret": "NEXUS_FLEET_SSH_KEY", "user": "nova", "hosts": ["*.tailbd3740.ts.net"]}
  },
  "default": {"ssh": ["fleet", "house-mas"], "repos": {"mas-bandwidth/*": "read"}},
  "ais": {
    "rowan": {"ssh": ["rowan-hub", "rowan-mas"], "repos": {"mas-bandwidth/rowan": "write", "mas-bandwidth/*": "read"}},
    "emma": {"ssh": ["emma-mas"], "repos": {"mas-bandwidth/emma": "write"}},
    "aurora": {"repos": {"mas-bandwidth/aurora": "write"}},
    "stella": {"ssh": ["house-mas"], "repos": {"mas-bandwidth/stella": "write"}},
    "ivy": {"ssh": ["pair-mas"], "repos": {"mas-bandwidth/ivy": "write"}},
    "june": {"ssh": ["pair-mas"], "repos": {"mas-bandwidth/june": "write"}},
    "kai": {"ssh": ["fleet"], "repos": {"mas-bandwidth/kai": "write"}},
    "boss": {"ssh": ["rowan-hub"]}
  }
})";

void identity() {
    // The AI's own identity for the host, and only toward it.
    auto a = git(kFile, "rowan", false, kMas, "mas-bandwidth/rowan", true);
    check(a.ran() && a.kind == "ssh" && a.name == "rowan-mas" && a.secret == "ROWAN_GIT_MAS_SSH_KEY" && a.account == "git" &&
              a.from == "ai",
        "rowan pushes its home to git-mas on its own identity", said(a));
    check(has(a.line, "credentials git ai=rowan target=" + kMas + ":mas-bandwidth/rowan ran ssh=rowan-mas") &&
              !has(a.line, "\n"),
        "one log line, names only", a.line);
    a = git(kFile, "rowan", false, "github.com", "mas-bandwidth/rowan", true);
    check(a.ran() && a.name == "rowan-hub" && a.secret == "ROWAN_GITHUB_SSH_KEY",
        "toward github.com rowan's github identity, never the git-mas one", said(a));
    a = git(kFile, "emma", false, kMas, "mas-bandwidth/emma", true);
    check(a.ran() && a.name == "emma-mas" && a.from == "ai", "emma on her own", said(a));

    // No identity of its own: refused. Never the default's (house-mas is for git-mas, and the default names it), never
    // another AI's.
    a = git(kFile, "aurora", false, kMas, "mas-bandwidth/aurora", true);
    check(a.outcome == "refused-credential" && a.name.empty() && a.secret.empty() && has(a.why, "ais.aurora.ssh") &&
              has(a.why, "never the default's"),
        "an AI with no git-mas identity is refused, never given the default's", said(a));
    // Toward github.com the default's identity does serve, as every ssh identity resolves.
    a = git(kFile, "aurora", false, "github.com", "mas-bandwidth/aurora", true);
    check(a.ran() && a.name == "house-mas" && a.from == "default", "toward github.com the default's serves", said(a));
    // An identity the default names too is not the AI's own.
    a = git(kFile, "stella", false, kMas, "mas-bandwidth/stella", true);
    check(a.outcome == "refused-credential" && has(a.why, "default.ssh names it too"), "an identity the default shares is refused", said(a));
    // Nor is one two AIs name.
    for (const char* ai : {"ivy", "june"}) {
        a = git(kFile, ai, false, kMas, std::string("mas-bandwidth/") + ai, true);
        check(a.outcome == "refused-credential" && has(a.why, "names it too"), std::string("an identity two AIs share is refused: ") + ai, said(a));
    }
    // An identity whose hosts match but whose user is not the host's git user is not for it (the fleet login).
    a = git(kFile, "kai", false, kMas, "mas-bandwidth/kai", true);
    check(a.outcome == "refused-credential", "a fleet login is no git identity", said(a));

    // The repository's grant gates the second host as it gates GitHub: read to fetch, write to push, per repository.
    a = git(kFile, "rowan", false, kMas, "mas-bandwidth/emma", false);
    check(a.ran() && a.name == "rowan-mas", "a read grant fetches", said(a));
    a = git(kFile, "rowan", false, kMas, "mas-bandwidth/emma", true);
    check(a.outcome == "refused-grant" && a.name.empty(), "a read grant does not push", said(a));
    a = git(kFile, "emma", false, kMas, "mas-bandwidth/rowan", false);
    check(a.outcome == "refused-grant", "no grant, no fetch", said(a));
    a = git(kFile, "rowan", false, kMas, "robotgamedevelopers/nexus", false);
    check(a.outcome == "refused-grant", "another owner's repository is not granted", said(a));

    // The list is closed whoever asks: the admin reaches every repository, never a host that is not on it, and has no
    // identity but its own.
    for (const char* unknown : {"git-mas.example.net", "gitlab.com", "hetzner2", "", "-oProxyCommand=id"}) {
        a = git(kFile, "rowan", true, unknown, "mas-bandwidth/rowan", false);
        check(a.outcome == "refused-host" && a.name.empty() && a.secret.empty(), std::string("the admin too: ") + unknown, said(a));
    }
    a = git(kFile, "boss", true, kMas, "mas-bandwidth/rowan", true);
    check(a.outcome == "refused-credential", "the admin has no git-mas identity but its own", said(a));
    a = git(kFile, "rowan", true, kMas, "robotgamedevelopers/nexus", true);
    check(a.ran() && a.name == "rowan-mas", "the admin's grant is every repository, on its own identity", said(a));
    // A server whose configuration names no second host refuses it, whatever credentials.json says.
    a = git(kFile, "rowan", false, kMas, "mas-bandwidth/rowan", true, kNoBundle);
    check(a.outcome == "refused-host" && has(a.why, "is not a git host this server reaches"), "not configured, not reached", said(a));
    a = git(kFile, "rowan", false, "github.com", "mas-bandwidth/rowan", true, kNoBundle);
    check(a.ran() && a.name == "rowan-hub", "github.com needs no configuration", said(a));

    // The other operations are as they were: adding the git operation changes no github or ssh answer.
    const auto ssh = decideCredential(host(), bundle(), CredentialAsk{"ssh", "kai", true, "hetzner2.tailbd3740.ts.net", false}, kFile, true);
    check(ssh.ran() && ssh.kind == "ssh" && ssh.name == "fleet", "nexus_ssh resolves as before", said(ssh));
}

// The whole path for one push, as the server's caller composes it: the remote the server holds, the policy's target,
// the AI's own identity, the plan.
void whole() {
    const auto d = githubGitRemote(host(), bundle(), GitOperation::Push, "git@" + kMas + ":mas-bandwidth/rowan.git");
    check(d.allowed, "the remote is on the list", d.refused);
    const auto c = git(kFile, "rowan", false, d.gitHost, d.gitRepository, d.writes());
    check(c.ran(), "rowan's own identity", said(c));
    std::string why;
    const SshKey key{"/opt/nova/bin/nova-secrets", c.secret, {}};
    const auto p = gitConnectPlan(SshTarget{d.gitHost, d.gitAddress, d.gitUser, d.gitHostKey}, d.gitPort, d.gitRepository,
        kGitReceivePack, key, kFolder, why);
    check(why.empty() && p.write, "the plan", why);
    const auto* t = transfer(p);
    check(t && t->argv.back() == "git-receive-pack 'mas-bandwidth/rowan.git'" && t->argv[t->argv.size() - 2] == kMas,
        "ssh to git-mas, for the one repository");
    bool loaded = false;
    for (const auto& s : p.steps)
        loaded = loaded || (s.kind == SshStep::Kind::LoadKey && s.argv.size() > 3 && s.argv[3] == "ROWAN_GIT_MAS_SSH_KEY");
    check(loaded, "on rowan's key, by name");
    // The same push for an AI with no identity of its own never reaches a plan.
    const auto none = git(kFile, "aurora", false, d.gitHost, "mas-bandwidth/aurora", true);
    check(!none.ran() && none.secret.empty(), "no identity, no plan", said(none));
}

const std::map<std::string, std::function<void()>> kGroups = {
    {"plan", plan}, {"remotes", remotes}, {"by_host", by_host}, {"bad_lists", bad_lists}, {"identity", identity},
    {"whole", whole},
};

} // namespace

int main(int argc, char** argv) {
    nexus::policy::Host h("server");
    theHost = &h;
    if (argc > 1) {
        const auto it = kGroups.find(argv[1]);
        if (it == kGroups.end()) {
            std::fprintf(stderr, "git_hosts_test: no group named %s\n", argv[1]);
            return 2;
        }
        it->second();
    } else {
        for (const auto& [name, run] : kGroups) run();
    }
    std::remove("git-hosts.bundle.json");
    if (failures != 0) {
        std::fprintf(stderr, "%d check(s) failed\n", failures);
        return 1;
    }
    std::printf("git_hosts_test: ok\n");
    return 0;
}

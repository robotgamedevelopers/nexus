// nexus_ssh and git-connect's primitives (src/server/ssh_call.h) and the fleet as the server reads it
// (src/server/fleet_read.h), with the shipped server policy's ssh_target and fleet (policy/rules/server/fleet.star) on a
// made-up inventory and tailnet. Ported from tools/secrets/ssh_test.go (PRs #479 and #481) and
// drivers/rpc/test_git_grant.py.
//
// Unit groups: logic only. No process, no clock, no socket, no network: each plan is read as data, the key's name is
// made up, and every fleet text is written here. `ssh_here_shell` is functional: it runs the ssh_here command under
// /bin/sh in its working directory (the shim connects nowhere: no ssh, no network), as the bench's shell would.
//
//   ssh_call_test            runs every unit group
//   ssh_call_test <group>    runs one

#include <sys/wait.h>

#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <functional>
#include <map>
#include <sstream>
#include <string>
#include <vector>

#include "policy/host.h"
#include "server/fleet_read.h"
#include "server/ssh_call.h"
#include "server/ssh_run.h"

namespace {

using namespace nexus::server;

int failures = 0;

#define CHECK(cond)                                                                       \
    do {                                                                                  \
        if (!(cond)) {                                                                    \
            std::fprintf(stderr, "%s:%d: CHECK failed: %s\n", __FILE__, __LINE__, #cond); \
            ++failures;                                                                   \
        }                                                                                 \
    } while (0)

#define CHECK_EQ(a, b)                                                                                          \
    do {                                                                                                        \
        const auto& a_ = (a);                                                                                   \
        const auto& b_ = (b);                                                                                   \
        if (!(a_ == b_)) {                                                                                      \
            std::fprintf(stderr, "%s:%d: CHECK_EQ failed: %s == %s\n", __FILE__, __LINE__, #a, #b);             \
            ++failures;                                                                                         \
        }                                                                                                       \
    } while (0)

bool contains(const std::string& s, const std::string& part) { return s.find(part) != std::string::npos; }

SshRequest req(const std::string& action, const std::string& host, const std::string& command = "",
    const std::string& path = "", const std::string& remote = "", bool sshHere = false) {
    SshRequest q;
    q.action = action;
    q.host = host;
    q.command = command;
    q.path = path;
    q.remote = remote;
    q.sshHere = sshHere;
    return q;
}

const SshTarget kHetzner{"hetzner1", "100.64.0.11", "nova", "hetzner1"};
const SshKey kKey{"/opt/nova/bin/nova-secrets", "NEXUS_FLEET_SSH_KEY",
    {"NOVA_SECRETS_STORE=/srv/secrets/store", "NOVA_SECRETS_SEAT=studio", "SSH_AUTH_SOCK=/login/agent",
        "SSH_AGENT_PID=7"}};
const SshCallFolder kFolder{"/var/tmp/nexus-ssh-1", "/var/tmp/nexus-fleet/known_hosts"};

SshCallPlan plan(const SshRequest& q, std::string& why) { return sshCallPlan(q, kHetzner, kKey, kFolder, why); }

std::vector<std::string> expectedOptions(const SshTarget& t) {
    std::vector<std::string> o = {"-F", "/dev/null", "-o", "IdentitiesOnly=yes", "-o",
        "IdentityFile=/var/tmp/nexus-ssh-1/identity.pub", "-o", "IdentityAgent=/var/tmp/nexus-ssh-1/agent.sock", "-o",
        "BatchMode=yes", "-o", "StrictHostKeyChecking=yes", "-o",
        "UserKnownHostsFile=/var/tmp/nexus-fleet/known_hosts", "-o", "GlobalKnownHostsFile=/dev/null", "-o",
        "UpdateHostKeys=no", "-o", "ConnectTimeout=15", "-o", "ClearAllForwardings=yes", "-o", "ForwardAgent=no", "-o",
        "ForwardX11=no", "-o", "PermitLocalCommand=no", "-o", "ControlMaster=no", "-o", "ControlPath=none", "-o",
        "User=" + t.user, "-o", "HostKeyAlias=" + t.hostKeyAlias};
    return o;
}

const SshStep* transfer(const SshCallPlan& p) {
    for (const auto& s : p.steps)
        if (s.kind == SshStep::Kind::Transfer) return &s;
    return nullptr;
}

// --- request: ssh.go's refusals, word for word where it had them ---------------------------------------------------

void request() {
    const std::vector<std::pair<std::string, SshRequest>> refused = {
        {"Name a fleet machine by its ssh name.", req("run", "-oProxyCommand=sh", "uptime")},
        {"Name a fleet machine by its ssh name.", req("run", "", "uptime")},
        {"Give the command to run.", req("run", "hetzner1", "  \n")},
        {"ssh_here is for run only.", req("copy_to", "hetzner1", "", "f", "/tmp/f", true)},
        {"Give the path on the machine.", req("copy_to", "hetzner1", "", "out.txt", "-oProxyCommand=x")},
        {"Give the path on the machine.", req("copy_from", "hetzner1", "", "a", "")},
        {"Give the path on the machine.", req("copy_from", "hetzner1", "", "a", "/x\n/y")},
        {"The action is run, copy_to or copy_from.", req("delete", "hetzner1", "", "out.txt", "/x")},
    };
    for (const auto& [why, q] : refused) CHECK_EQ(checkSshRequest(q), why);
    // Every host spelling ssh could read as an option, a user or a second argument.
    for (const char* host : {"-oProxyCommand=sh", "-F/dev/stdin", "nova@hetzner1", "hetzner1 uptime", "hetzner1:22",
             "[::1]", ".hidden", "_x", "hetzner1\n", "h;id"}) {
        CHECK_EQ(checkSshRequest(req("run", host, "uptime")), std::string("Name a fleet machine by its ssh name."));
    }
    // copy_from's file in the home, by name (ssh.go's homeFolder; the descriptor checks are the caller's).
    for (const auto& [path, why] : std::map<std::string, std::string>{
             {"", "Name a file in your home."}, {"sub/", "Name a file in your home."},
             {"..", "Name a file in your home, not a folder."}, {"sub/..", "Name a file in your home, not a folder."},
             {".", "Name a file in your home, not a folder."}, {".git", "Name a file in your home, not a folder."},
             {".git/hooks/pre-commit", "The file must be in your home, outside its .git."}}) {
        CHECK_EQ(checkSshRequest(req("copy_from", "hetzner1", "", path, "/x")), why);
    }
    CHECK_EQ(checkSshRequest(req("copy_to", "hetzner1", "", "", "/x")), std::string("Name a file in your home."));
    CHECK_EQ(checkSshRequest(req("copy_to", "hetzner1", "", ".git/hooks", "/x")),
        std::string("The file must be in your home, outside its .git."));
    // A timeout of at most 61 minutes (a job's wait of an hour and its slack); none is 10 minutes.
    auto q = req("run", "hetzner1", "uptime");
    q.timeoutSeconds = kSshMaxTimeoutSeconds + 1;
    CHECK(contains(checkSshRequest(q), "at most 61 minutes"));
    q.timeoutSeconds = -1;
    CHECK(contains(checkSshRequest(q), "at most 61 minutes"));
    q.timeoutSeconds = kSshMaxTimeoutSeconds;
    CHECK(checkSshRequest(q).empty());
    q.timeoutSeconds = 30;
    CHECK(checkSshRequest(q).empty());
    q.command = std::string("a\0b", 3);
    CHECK_EQ(checkSshRequest(q), std::string("A value holds a NUL byte."));
    // The good shapes.
    CHECK(checkSshRequest(req("run", "hetzner1", "uptime")).empty());
    CHECK(checkSshRequest(req("run", "HETZNER1.tail1234.ts.net", "uptime", "", "", true)).empty());
    CHECK(checkSshRequest(req("copy_to", "amd-2", "", "out.txt", "/tmp/o")).empty());
    CHECK(checkSshRequest(req("copy_from", "amd-2", "", "sub/got.txt", "/r")).empty());
}

// --- target: the floor under the policy's answer -------------------------------------------------------------------

void target() {
    CHECK(checkSshTarget(kHetzner).empty());
    CHECK(checkSshTarget({"amd-2", "amd-2", "nova", ""}).empty());
    for (const char* address : {"-oProxyCommand=sh", "", "nova@100.64.0.11", "100.64.0.11 x", "fd7a::1", "[::1]"})
        CHECK(!checkSshTarget({"hetzner1", address, "nova", ""}).empty());
    for (const char* user : {"", "-l", "root@x", "Nova", "a b", "x:y", "averyveryveryveryveryverylongloginname"})
        CHECK(!checkSshTarget({"hetzner1", "100.64.0.11", user, ""}).empty());
    CHECK(!checkSshTarget({"hetzner1", "100.64.0.11", "nova", "-x"}).empty());
    CHECK(!checkSshTarget({"-h", "100.64.0.11", "nova", ""}).empty());
}

// --- plan: the per-call agent, the key through stdin, the options --------------------------------------------------

void planned() {
    std::string why;
    auto p = plan(req("run", "hetzner1", "uptime"), why);
    CHECK(why.empty());
    CHECK_EQ(p.steps.size(), std::size_t(5));
    if (p.steps.size() != 5) return;
    CHECK_EQ(p.agentSocket, std::string("/var/tmp/nexus-ssh-1/agent.sock"));
    CHECK_EQ(p.publicKey, std::string("/var/tmp/nexus-ssh-1/identity.pub"));
    CHECK_EQ(p.timeoutSeconds, kSshTimeoutSeconds);
    CHECK_EQ(p.outputLimit, kSshOutputLimit);

    const auto& agent = p.steps[0];
    CHECK(agent.kind == SshStep::Kind::StartAgent);
    CHECK_EQ(agent.argv, (std::vector<std::string>{"/usr/bin/ssh-agent", "-D", "-a", p.agentSocket}));
    CHECK_EQ(agent.environment, (std::vector<std::string>{"PATH=/usr/bin:/bin"}));

    // The key: nova-secrets hands the one value to a shell whose builtin printf writes it to ssh-add's standard input;
    // the agent forgets it a minute after the call's limit. ssh-add alone is told the call's socket, in the shell text:
    // no step's environment holds SSH_AUTH_SOCK.
    const auto& load = p.steps[1];
    CHECK(load.kind == SshStep::Kind::LoadKey);
    CHECK_EQ(load.argv, (std::vector<std::string>{"/opt/nova/bin/nova-secrets", "exec", "--only",
                            "NEXUS_FLEET_SSH_KEY", "--", "/bin/sh", "-c",
                            "printf '%s\\n' \"$NEXUS_FLEET_SSH_KEY\" | SSH_AUTH_SOCK='/var/tmp/nexus-ssh-1/agent.sock' "
                            "/usr/bin/ssh-add -q -t 660 -"}));
    CHECK_EQ(load.environment, (std::vector<std::string>{"NOVA_SECRETS_STORE=/srv/secrets/store",
                                   "NOVA_SECRETS_SEAT=studio", "PATH=/usr/bin:/bin"}));

    const auto& pub = p.steps[2];
    CHECK(pub.kind == SshStep::Kind::ReadPublicKey);
    CHECK_EQ(pub.argv, (std::vector<std::string>{"/usr/bin/env", "SSH_AUTH_SOCK=/var/tmp/nexus-ssh-1/agent.sock",
                           "/usr/bin/ssh-add", "-L"}));
    CHECK_EQ(pub.environment, (std::vector<std::string>{"PATH=/usr/bin:/bin"}));
    CHECK_EQ(pub.output, p.publicKey);

    auto argv = std::vector<std::string>{"/usr/bin/ssh"};
    const auto o = expectedOptions(kHetzner);
    argv.insert(argv.end(), o.begin(), o.end());
    argv.insert(argv.end(), {"--", "100.64.0.11", "uptime"});
    CHECK_EQ(p.steps[3].argv, argv);
    CHECK(p.steps[3].kind == SshStep::Kind::Transfer);
    CHECK_EQ(p.steps[3].environment, (std::vector<std::string>{"PATH=/usr/bin:/bin", "HOME=/var/tmp/nexus-ssh-1"}));
    CHECK(p.steps[4].kind == SshStep::Kind::StopAgent && p.steps[4].argv.empty());

    // A timeout given is the plan's, and the key's life follows it.
    auto q = req("run", "hetzner1", "uptime");
    q.timeoutSeconds = 30;
    p = plan(q, why);
    CHECK_EQ(p.timeoutSeconds, 30);
    CHECK(contains(p.steps[1].argv.back(), "-t 90 -"));

    // Copies go through the call's folder with scp.
    p = plan(req("copy_to", "hetzner1", "", "sub/out.txt", "/tmp/o"), why);
    CHECK(why.empty());
    const auto* t = transfer(p);
    CHECK(t != nullptr);
    if (t) {
        CHECK_EQ(t->argv[0], std::string("/usr/bin/scp"));
        CHECK_EQ(t->argv[1], std::string("-q"));
        CHECK_EQ(std::vector<std::string>(t->argv.end() - 3, t->argv.end()),
            (std::vector<std::string>{"--", "/var/tmp/nexus-ssh-1/out/out.txt", "100.64.0.11:/tmp/o"}));
    }
    CHECK_EQ(p.stageFrom, std::string("sub/out.txt"));
    CHECK_EQ(p.staged, std::string("/var/tmp/nexus-ssh-1/out/out.txt"));
    CHECK(p.deliverTo.empty() && p.incoming.empty());
    p = plan(req("copy_from", "hetzner1", "", "sub/got.txt", "/r"), why);
    t = transfer(p);
    CHECK(t != nullptr);
    if (t)
        CHECK_EQ(std::vector<std::string>(t->argv.end() - 3, t->argv.end()),
            (std::vector<std::string>{"--", "100.64.0.11:/r", "/var/tmp/nexus-ssh-1/incoming"}));
    CHECK_EQ(p.deliverTo, std::string("sub/got.txt"));
    CHECK(p.stageFrom.empty());

    // A refused request, target, key or folder is no plan at all.
    p = plan(req("run", "-oProxyCommand=sh", "uptime"), why);
    CHECK(p.steps.empty() && why == "Name a fleet machine by its ssh name.");
    p = sshCallPlan(req("run", "hetzner1", "uptime"), {"hetzner1", "-oProxyCommand=sh", "nova", ""}, kKey, kFolder, why);
    CHECK(p.steps.empty() && !why.empty());
    for (const char* name : {"", "lower", "A-B", "1X", "K$(id)"}) {
        auto key = kKey;
        key.name = name;
        p = sshCallPlan(req("run", "hetzner1", "uptime"), kHetzner, key, kFolder, why);
        CHECK(p.steps.empty() && contains(why, "environment variable name"));
    }
    for (const char* dir : {"", "relative", "/", "/a/../b", "/a b", "/a:b",
             "/var/tmp/a-very-long-folder-name-that-will-not-fit-a-unix-socket-path-on-macos-at-all-0123456789"}) {
        p = sshCallPlan(req("run", "hetzner1", "uptime"), kHetzner, kKey, {dir, kFolder.knownHosts}, why);
        CHECK(p.steps.empty() && !why.empty());
    }
    for (const char* known : {"", "known_hosts", "/Users/server/.ssh/known_hosts", "/a/.ssh/x"}) {
        p = sshCallPlan(req("run", "hetzner1", "uptime"), kHetzner, kKey, {kFolder.dir, known}, why);
        CHECK(p.steps.empty() && contains(why, "known_hosts"));
    }
}

// --- never the login's ssh: no ~/.ssh, no -A, no inherited agent ----------------------------------------------------

void never_login_ssh() {
    std::vector<SshCallPlan> plans;
    std::string why;
    plans.push_back(plan(req("run", "hetzner1", "uptime"), why));
    plans.push_back(plan(req("run", "hetzner1", "ssh hetzner1 true", "", "", true), why));
    plans.push_back(plan(req("copy_to", "hetzner1", "", "a", "/b"), why));
    plans.push_back(plan(req("copy_from", "hetzner1", "", "a", "/b"), why));
    plans.push_back(gitConnectPlan("o/r", kGitUploadPack, kKey, kFolder, why));
    plans.push_back(gitConnectPlan("o/r", kGitReceivePack, kKey, kFolder, why));
    for (const auto& p : plans) {
        CHECK(!p.steps.empty());
        bool sawF = false;
        for (const auto& step : p.steps) {
            for (std::size_t i = 0; i < step.argv.size(); ++i) {
                const auto& a = step.argv[i];
                CHECK(!contains(a, ".ssh"));
                CHECK(a.rfind("~", 0) != 0);
                CHECK(a != "-A" && !contains(a, "ForwardAgent=yes"));
                // The admin's path and git-connect forward nothing.
                if (a.rfind("ForwardAgent=", 0) == 0) CHECK_EQ(a, std::string("ForwardAgent=no"));
                // Any IdentityAgent or IdentityFile is the call's own.
                if (a.rfind("IdentityAgent=", 0) == 0) CHECK_EQ(a, "IdentityAgent=" + p.agentSocket);
                if (a.rfind("IdentityFile=", 0) == 0) CHECK_EQ(a, "IdentityFile=" + p.publicKey);
                if (a == "-F" && i + 1 < step.argv.size() && step.argv[i + 1] == "/dev/null") sawF = true;
            }
            // No step's environment holds an SSH_ variable: the login's (in the key's environment) never reaches a
            // step, and the call's own socket is named only on ssh-add's command line.
            for (const auto& e : step.environment) {
                CHECK(e.rfind("SSH_", 0) != 0);
                CHECK(!contains(e, "/login/agent"));
            }
            if (step.kind == SshStep::Kind::Transfer) {
                CHECK(sawF);
                CHECK(std::find(step.argv.begin(), step.argv.end(), "IdentitiesOnly=yes") != step.argv.end());
                CHECK(std::find(step.argv.begin(), step.argv.end(), "BatchMode=yes") != step.argv.end());
                CHECK(std::find(step.argv.begin(), step.argv.end(), "StrictHostKeyChecking=yes") != step.argv.end());
            }
        }
        // The key's value is never in a plan: only its name.
        for (const auto& step : p.steps)
            for (const auto& a : step.argv) CHECK(!contains(a, "BEGIN OPENSSH PRIVATE KEY"));
    }
}

// --- ssh_here: the shim's and the wrap's text, and the command that carries them -----------------------------------

void ssh_here_text() {
    std::string why;
    const auto p = plan(req("run", "hetzner1", "x", "", "", true), why);
    const auto* t = transfer(p);
    CHECK(t != nullptr);
    if (!t) return;
    // The command goes after the address, as one argument: sh -c of the wrap, named by the fleet name.
    CHECK_EQ(t->argv[t->argv.size() - 2], std::string("100.64.0.11"));
    const auto& command = t->argv.back();
    CHECK_EQ(command, sshHereCommand("hetzner1", "x"));
    CHECK(command.rfind("/bin/sh -c '", 0) == 0);
    CHECK(contains(command, " nexus-ssh-here 'hetzner1' 'x' '#!/bin/sh\n"));
    // Without ssh_here the command goes as it is.
    const auto plain = plan(req("run", "hetzner1", "ssh hetzner1 true"), why);
    CHECK_EQ(transfer(plain)->argv.back(), std::string("ssh hetzner1 true"));
    // The shim and the wrap, as ssh.go had them.
    CHECK(contains(kSshHereShim, "here=$NEXUS_SSH_HERE"));
    CHECK(contains(kSshHereShim, "-[BbcDEeFIiJLlmOoPpQRSWw]) shift 2 ;;"));
    CHECK(contains(kSshHereShim, "reaches only $here itself; reach ${name:-another machine} with nexus_ssh"));
    CHECK(contains(kSshHereShim, "never a login shell"));
    CHECK(contains(kSshHereShim, "exec /bin/sh -c \"$*\""));
    CHECK(contains(kSshHereWrap, "trap 'rm -rf \"$d\"' EXIT"));
    CHECK(contains(kSshHereWrap, "PATH=\"$d:$PATH\" NEXUS_SSH_HERE=\"$1\""));
    // Quoting: a quote in the command is closed, escaped and reopened, so nothing in it is shell syntax remotely.
    CHECK_EQ(shellQuote("it's"), std::string("'it'\\''s'"));
    CHECK(contains(sshHereCommand("hetzner1", "echo 'a'; $(id)"), "'echo '\\''a'\\''; $(id)'"));
}

// --- ssh_here under /bin/sh (functional): a bench script's own ssh runs on the bench ------------------------------

int runOnBench(const std::string& command, const std::string& stdin, std::string& out) {
    {
        std::ofstream("ssh_here_cmd.sh") << sshHereCommand("hetzner1", command);
        std::ofstream("ssh_here_in.txt") << stdin;
    }
    const int status = std::system("env -i PATH=/usr/bin:/bin HOME=. TMPDIR=. /bin/sh ./ssh_here_cmd.sh "
                                   "< ssh_here_in.txt > ssh_here_out.txt 2>&1");
    std::ifstream in("ssh_here_out.txt");
    std::stringstream s;
    s << in.rdbuf();
    out = s.str();
    return WIFEXITED(status) ? WEXITSTATUS(status) : -1;
}

void ssh_here_shell() {
    struct Case {
        std::string command, stdin, out;
        int code;
    };
    for (const auto& c : std::vector<Case>{
             {"ssh -o BatchMode=yes nova@hetzner1.tailbd3740.ts.net \"set -eu; echo 'it ran'; exit 3\"", "",
                 "it ran\n", 3},
             {"printf 'a tar\\n' | ssh -T -oBatchMode=yes hetzner1 cat", "", "a tar\n", 0},
             {"ssh hetzner1 cat", "from stdin\n", "from stdin\n", 0},
             {"ssh -p 22 -l nova hetzner1 echo two words", "", "two words\n", 0},
         }) {
        std::string out;
        CHECK_EQ(runOnBench(c.command, c.stdin, out), c.code);
        CHECK_EQ(out, c.out);
    }
    std::string out;
    CHECK_EQ(runOnBench("ssh -o BatchMode=yes nova@amd-2 true", "", out), 255);
    CHECK(contains(out, "reaches only hetzner1 itself; reach amd-2 with nexus_ssh"));
    CHECK_EQ(runOnBench("ssh hetzner1", "", out), 255);
    CHECK(contains(out, "never a login shell"));
    std::remove("ssh_here_cmd.sh");
    std::remove("ssh_here_in.txt");
    std::remove("ssh_here_out.txt");
}

// --- git-connect ----------------------------------------------------------------------------------------------------

void git() {
    std::string why;
    for (const auto& [asked, name] : std::map<std::string, std::string>{{"o/r", "o/r"}, {"o/r.git", "o/r"},
             {"o/r/", "o/r"}, {"robotgamedevelopers/nexus.git", "robotgamedevelopers/nexus"},
             {"a-b_c/x.y-z", "a-b_c/x.y-z"}}) {
        CHECK_EQ(gitRepository(asked, why), name);
        CHECK(why.empty());
    }
    for (const char* bad : {"", "o", "/r", "o/", "-o/r", "o/r/x", "o/../r", "o/r..x", "o.x/r", "o/r 'x'", "o/r;id",
             "o/r\n", "../o/r"}) {
        why.clear();
        CHECK(gitRepository(bad, why).empty());
        CHECK_EQ(why, std::string("Invalid GitHub repository."));
    }
    auto p = gitConnectPlan("robotgamedevelopers/nexus.git", kGitUploadPack, kKey, kFolder, why);
    CHECK(why.empty());
    CHECK(!p.write);
    CHECK_EQ(p.timeoutSeconds, 0);
    CHECK_EQ(p.steps.size(), std::size_t(5));
    const auto* t = transfer(p);
    CHECK(t != nullptr);
    if (t) {
        auto argv = std::vector<std::string>{"/usr/bin/ssh", "-T"};
        const auto o = expectedOptions(gitHubTarget());
        argv.insert(argv.end(), o.begin(), o.end());
        argv.insert(argv.end(), {"-p", "22", "--", "github.com", "git-upload-pack 'robotgamedevelopers/nexus.git'"});
        CHECK_EQ(t->argv, argv);
    }
    CHECK(contains(gitHubTarget().user, "git"));
    p = gitConnectPlan("o/r", kGitReceivePack, kKey, kFolder, why);
    CHECK(why.empty() && p.write);
    CHECK_EQ(transfer(p)->argv.back(), std::string("git-receive-pack 'o/r.git'"));
    p = gitConnectPlan("o/r", "git-upload-archive", kKey, kFolder, why);
    CHECK(p.steps.empty() && why == "Unknown Git service.");
    p = gitConnectPlan("o/../r", kGitUploadPack, kKey, kFolder, why);
    CHECK(p.steps.empty() && why == "Invalid GitHub repository.");
}

// --- the fleet's texts --------------------------------------------------------------------------------------------

const char* kInventory = R"({"result":{"status":"ok"},"items":[
 {"fields":{"name":"hetzner1","address":"100.64.0.11","user":"nova","os":"ubuntu","arch":"x86_64","cores":16,
            "roles":["bench","runner"],"runners":4,"note":"bench"}},
 {"fields":{"name":"amd-2","address":"","user":"nova","os":"ubuntu","cores":"32","roles":"bench,gpu","runners":0}},
 {"fields":{"name":"captain","address":"captain","user":"glenn","os":"windows","cores":24}},
 {"fields":{"name":"nouser","address":"100.64.0.40"}},
 {"fields":{"name":"studio","address":"100.76.29.55","user":"glenn","os":"macos","cores":28}}]})";

const char* kTailnet = R"({"Version":"1.104.7","BackendState":"Running",
 "Self":{"HostName":"studio","DNSName":"studio.tailbd3740.ts.net.","OS":"macOS",
         "TailscaleIPs":["100.76.29.55","fd7a:115c:a1e0::503b:1d39"],"Tags":["tag:control"],"Online":true,
         "LastSeen":"0001-01-01T00:00:00Z"},
 "Peer":{
  "nodekey:1":{"HostName":"hetzner1","DNSName":"hetzner1.tailbd3740.ts.net.","OS":"linux",
               "TailscaleIPs":["100.64.0.11"],"Tags":["tag:bench"],"Online":true,"LastSeen":"2026-11-30T10:00:00Z"},
  "nodekey:2":{"HostName":"AMD-2 box","DNSName":"amd-2.tailbd3740.ts.net.","OS":"linux",
               "TailscaleIPs":["100.64.0.22","fd7a::22"],"Online":false,"LastSeen":"2026-11-29T08:00:00Z"},
  "nodekey:3":{"HostName":"ghost","DNSName":"ghost.tailbd3740.ts.net.","OS":"linux",
               "TailscaleIPs":["100.64.0.99"],"Online":true}}})";

const char* kRented = R"({"items":[{"fields":{"name":"spot-1","provider":"aws","address":"100.64.0.50","user":"ubuntu",
 "price":"0.40","purpose":"perf run","rented_by":"rowan","rented_at":"2026-11-30T09:00:00Z",
 "return_by":"2026-11-30T21:00:00Z"}}]})";

void fleet_parse() {
    std::vector<FleetMachine> machines;
    std::string why;
    CHECK(parseMachines(kInventory, machines, why));
    CHECK_EQ(machines.size(), std::size_t(5));
    if (machines.size() == 5) {
        CHECK_EQ(machines[0].name, std::string("hetzner1"));
        CHECK_EQ(machines[0].cores, 16);
        CHECK_EQ(machines[0].roles, (std::vector<std::string>{"bench", "runner"}));
        CHECK_EQ(machines[0].runners, 4);
        CHECK_EQ(machines[1].cores, 32);
        CHECK_EQ(machines[1].roles, (std::vector<std::string>{"bench", "gpu"}));
        CHECK(machines[3].user.empty());
    }
    for (const char* bad : {"not json", R"({"items":[{"fields":{}}]})", R"({"result":{}})", "[]",
             R"({"items":[{"fields":{"name":""}}]})"}) {
        why.clear();
        CHECK(!parseMachines(bad, machines, why));
        CHECK(contains(why, "could not be read") && machines.empty());
    }
    std::vector<TailnetNode> nodes;
    CHECK(parseTailnet(kTailnet, nodes, why));
    CHECK_EQ(nodes.size(), std::size_t(4));
    if (nodes.size() == 4) {
        CHECK(nodes[0].self && nodes[0].online && nodes[0].name == "studio" && nodes[0].lastSeen.empty());
        CHECK_EQ(nodes[0].dnsName, std::string("studio.tailbd3740.ts.net"));
        bool amd = false;
        for (const auto& n : nodes)
            if (n.name == "amd-2") {
                amd = true;
                CHECK(!n.online && n.hostName == "AMD-2 box");
                CHECK_EQ(n.addresses, (std::vector<std::string>{"100.64.0.22", "fd7a::22"}));
            }
        CHECK(amd);
    }
    for (const char* bad : {"", "{}", R"({"Self":1})", R"({"Self":{"HostName":"a"},"Peer":[1]})",
             R"({"Self":{"OS":"linux"}})"}) {
        why.clear();
        CHECK(!parseTailnet(bad, nodes, why));
        CHECK(contains(why, "could not be read") && nodes.empty());
    }
    std::vector<RentedMachine> rented;
    CHECK(parseRented(kRented, rented, why));
    CHECK(rented.size() == 1 && rented[0].returnBy == "2026-11-30T21:00:00Z" && rented[0].rentedBy == "rowan");
    // The policy's context carries every field.
    CHECK(parseMachines(kInventory, machines, why) && parseTailnet(kTailnet, nodes, why));
    const auto ctx = fleetContext(machines, nodes, rented);
    CHECK(contains(ctx, "\"host_name\"") && contains(ctx, "\"AMD-2 box\""));
    CHECK(contains(ctx, "\"return_by\"") && contains(ctx, "\"2026-11-30T21:00:00Z\""));
}

// --- the shipped server policy: ssh_target and fleet on the made-up fleet -------------------------------------------

struct Fleet {
    std::vector<FleetMachine> machines;
    std::vector<TailnetNode> tailnet;
    std::vector<RentedMachine> rented;
};

Fleet madeUp() {
    Fleet f;
    std::string why;
    parseMachines(kInventory, f.machines, why);
    parseTailnet(kTailnet, f.tailnet, why);
    parseRented(kRented, f.rented, why);
    return f;
}

void policy_ssh_target() {
    nexus::policy::Host host("server");
    const auto f = madeUp();
    SshTarget t;
    std::string why;
    // A tailscale name, in any spelling, reaches the inventory's address and user, its key known by its name.
    for (const char* name : {"hetzner1", "HETZNER1", "hetzner1.tailbd3740.ts.net", "hetzner1.", "100.64.0.11"}) {
        CHECK(policySshTarget(host, {}, name, f.machines, f.tailnet, t, why));
        CHECK(why.empty());
        CHECK_EQ(t.address, std::string("100.64.0.11"));
        CHECK_EQ(t.user, std::string("nova"));
        CHECK_EQ(t.hostKeyAlias, std::string("hetzner1"));
        CHECK_EQ(t.host, std::string(name));
    }
    // No address in the inventory: the tailnet's IPv4 address.
    CHECK(policySshTarget(host, {}, "amd-2", f.machines, f.tailnet, t, why));
    CHECK_EQ(t.address, std::string("100.64.0.22"));
    // Not on the tailnet: the inventory's address.
    CHECK(policySshTarget(host, {}, "captain", f.machines, f.tailnet, t, why));
    CHECK(t.address == "captain" && t.user == "glenn");
    // Unknown names are refused loudly, with the names the inventory knows.
    for (const char* name : {"ghost", "github.com", "localhost", "evil.example", "hetzner1.evil.example",
             "hetzner1.a.b.ts.net"}) {
        CHECK(!policySshTarget(host, {}, name, f.machines, f.tailnet, t, why));
        CHECK(contains(why, std::string(name) + " is not a fleet machine. Known machines: amd-2, captain, hetzner1, "
                                                 "nouser, studio."));
        CHECK(t.address.empty());
    }
    // This machine, by name, MagicDNS name or address.
    for (const char* name : {"studio", "studio.tailbd3740.ts.net", "100.76.29.55"}) {
        CHECK(!policySshTarget(host, {}, name, f.machines, f.tailnet, t, why));
        CHECK(contains(why, "is this machine"));
    }
    CHECK(!policySshTarget(host, {}, "nouser", f.machines, f.tailnet, t, why));
    CHECK(contains(why, "nouser has no user in the fleet's inventory"));
    // An inventory row the policy would pass but ssh would read as an option is refused by the floor.
    auto bad = f.machines;
    bad.push_back({"weird", "-oProxyCommand=sh", "nova", "", "", "", 0, 0, {}});
    CHECK(!policySshTarget(host, {}, "weird", bad, f.tailnet, t, why));
    CHECK(contains(why, "cannot be used"));
    bad.back() = {"weird2", "100.64.0.3", "-lroot", "", "", "", 0, 0, {}};
    CHECK(!policySshTarget(host, {}, "weird2", bad, f.tailnet, t, why));
    CHECK(contains(why, "cannot be used"));

    // An AI's own call (login given): its own login on every fleet machine, this one included, never the
    // inventory's user; never glenn, nova or root; still only fleet machines.
    for (const char* name : {"hetzner1", "studio", "studio.tailbd3740.ts.net", "nouser", "captain"}) {
        CHECK(policySshTarget(host, {}, name, f.machines, f.tailnet, t, why, "stella"));
        CHECK(why.empty());
        CHECK_EQ(t.user, std::string("stella"));
    }
    CHECK(policySshTarget(host, {}, "studio", f.machines, f.tailnet, t, why, "stella"));
    CHECK(t.address == "100.76.29.55" && t.hostKeyAlias == "studio");
    for (const char* login : {"glenn", "nova", "root"}) {
        CHECK(!policySshTarget(host, {}, "hetzner1", f.machines, f.tailnet, t, why, login));
        CHECK(contains(why, std::string("never logs in as ") + login));
    }
    CHECK(!policySshTarget(host, {}, "ghost", f.machines, f.tailnet, t, why, "stella"));
    CHECK(contains(why, "ghost is not a fleet machine"));
    CHECK(!policySshTarget(host, {}, "hetzner1", f.machines, f.tailnet, t, why, "-lroot"));
    CHECK(contains(why, "cannot be used"));
}

void policy_fleet() {
    nexus::policy::Host host("server");
    const auto f = madeUp();
    std::string text, why;
    CHECK(policyFleetView(host, {}, "machines", "", f.machines, f.tailnet, f.rented, text, why));
    CHECK(why.empty());
    CHECK(contains(text, "hetzner1  os=ubuntu cores=16 roles=bench,runner runners=4 online"));
    CHECK(contains(text, "amd-2  os=ubuntu cores=32 roles=bench,gpu runners=0 offline"));
    CHECK(contains(text, "captain  os=windows cores=24 roles=- runners=0 not on the tailnet"));
    CHECK(text.find("amd-2") < text.find("captain"));

    CHECK(policyFleetView(host, {}, "host", "AMD-2.tailbd3740.ts.net", f.machines, f.tailnet, f.rented, text, why));
    CHECK(contains(text, "name: amd-2"));
    CHECK(contains(text, "tailnet: amd-2.tailbd3740.ts.net  100.64.0.22 fd7a::22"));
    CHECK(contains(text, "online: no  last seen: 2026-11-29T08:00:00Z"));
    CHECK(policyFleetView(host, {}, "host", "ghost", f.machines, f.tailnet, f.rented, text, why));
    CHECK(contains(text, "on the tailnet, not in the inventory"));
    CHECK(policyFleetView(host, {}, "host", "captain", f.machines, f.tailnet, f.rented, text, why));
    CHECK(contains(text, "tailnet: not on the tailnet"));
    CHECK(!policyFleetView(host, {}, "host", "nowhere", f.machines, f.tailnet, f.rented, text, why));
    CHECK(contains(why, "nowhere is neither in the inventory nor on the tailnet. Known machines: amd-2, captain"));
    CHECK(!policyFleetView(host, {}, "host", "", f.machines, f.tailnet, f.rented, text, why));
    CHECK(contains(why, "host takes a machine's name"));

    // The tailnet joined with the inventory: mismatches both ways are flagged.
    CHECK(policyFleetView(host, {}, "tailnet", "", f.machines, f.tailnet, f.rented, text, why));
    CHECK(contains(text, "ghost  100.64.0.99  online"));
    CHECK(contains(text, "ghost  100.64.0.99  online  last seen -  os=linux tags=-  NOT IN THE INVENTORY"));
    CHECK(contains(text, "studio  100.76.29.55 fd7a:115c:a1e0::503b:1d39  online  last seen -  os=macOS "
                         "tags=tag:control  (this machine)"));
    CHECK(contains(text, "captain  IN THE INVENTORY, NOT ON THE TAILNET"));
    CHECK(contains(text, "nouser  IN THE INVENTORY, NOT ON THE TAILNET"));
    CHECK(!contains(text, "hetzner1  IN THE INVENTORY"));
    CHECK(!contains(text, "hetzner1  100.64.0.11  online  last seen 2026-11-30T10:00:00Z  os=linux tags=tag:bench  NOT"));

    CHECK(policyFleetView(host, {}, "rented", "", f.machines, f.tailnet, f.rented, text, why));
    CHECK(contains(text, "spot-1  aws 100.64.0.50  price=0.40  by rowan at 2026-11-30T09:00:00Z  return by "
                         "2026-11-30T21:00:00Z  perf run"));
    CHECK(policyFleetView(host, {}, "rented", "", f.machines, f.tailnet, {}, text, why));
    CHECK_EQ(text, std::string("No machines are rented."));

    // No writes: any other verb is refused, and says where a change goes.
    for (const char* verb : {"up", "remove", "set", "", "plays"}) {
        CHECK(!policyFleetView(host, {}, verb, "", f.machines, f.tailnet, f.rented, text, why));
        CHECK(contains(why, "nexus_fleet reads: machines, host, tailnet, rented"));
        CHECK(contains(why, "nova-fleet play"));
    }
}

// --- an AI's own call: its own key, its own login, its own agent forwarded, and nothing else -------------------------

// The server's key binding for an AI's call: nexus-server's seat and key file; the name is the AI's (aiSshCallPlan
// replaces whatever is given).
const SshKey kServerKey{"/opt/nova/bin/nova-secrets", "NEXUS_FLEET_SSH_KEY",
    {"NOVA_SECRETS_STORE=/srv/secrets/store", "SSH_AUTH_SOCK=/login/agent", "SSH_AGENT_PID=7"}, "",
    "/Users/glenn/.config/nova-secrets/nexus-server.key", "nexus-server"};

SshCallPlan aiPlan(const SshRequest& q, const std::string& ai, const std::string& unixUser, std::string& why,
    const SshTarget& t = kHetzner) {
    return aiSshCallPlan(q, aiSshCaller(ai, unixUser), "glenn", t, kServerKey, kFolder, why);
}

void ai_call() {
    // Who calls, its login and its key.
    CHECK_EQ(aiSshCaller("stella", "").login, std::string("stella"));
    CHECK_EQ(aiSshCaller("stella", "stella2").login, std::string("stella2"));
    CHECK_EQ(aiSshKeyName("stella"), std::string("ID_STELLA"));
    CHECK_EQ(aiSshKeyName("aurora"), std::string("ID_AURORA"));
    CHECK_EQ(aiSshKeyName("ai-2"), std::string("ID_AI_2"));
    for (const char* bad : {"", "Stella", "-x", "a b", "a$b", "_x"}) CHECK(aiSshKeyName(bad).empty());
    for (const char* refused : {"glenn", "nova", "root"}) CHECK(contains(aiLoginRefusal(refused, "person"), "never"));
    CHECK(contains(aiLoginRefusal("person", "person"), "the person"));
    CHECK(!aiLoginRefusal("-l", "glenn").empty());
    CHECK(aiLoginRefusal("stella", "glenn").empty());

    std::string why;
    for (const auto& q : {req("run", "hetzner1", "uptime"), req("copy_to", "hetzner1", "", "a", "/b"),
             req("copy_from", "hetzner1", "", "a", "/b")}) {
        const auto p = aiPlan(q, "stella", "", why);
        CHECK(why.empty());
        CHECK_EQ(p.steps.size(), std::size_t(5));
        if (p.steps.size() != 5) continue;
        // The key loaded is the AI's own, from the server's seat: never the name the binding came with.
        CHECK_EQ(std::vector<std::string>(p.steps[1].argv.begin(), p.steps[1].argv.begin() + 10),
            (std::vector<std::string>{"/opt/nova/bin/nova-secrets", "exec", "--only", "ID_STELLA", "--key",
                "/Users/glenn/.config/nova-secrets/nexus-server.key", "--as", "nexus-server", "--", "/bin/sh"}));
        CHECK(contains(p.steps[1].argv.back(), "\"$ID_STELLA\" | SSH_AUTH_SOCK='" + p.agentSocket + "' "));
        CHECK(!contains(p.steps[1].argv.back(), "NEXUS_FLEET_SSH_KEY"));
        // Every ssh or scp: the AI's own login, the call's own agent for identity and for forwarding, nothing else.
        const auto* t = transfer(p);
        CHECK(t != nullptr);
        if (t == nullptr) continue;
        const auto has = [&](const std::string& a) {
            return std::find(t->argv.begin(), t->argv.end(), a) != t->argv.end();
        };
        CHECK(has("User=stella"));
        CHECK(!has("User=nova"));
        CHECK(has("IdentityAgent=" + p.agentSocket));
        CHECK(has("IdentitiesOnly=yes"));
        CHECK(has("ForwardAgent=" + p.agentSocket));
        CHECK(!has("-A") && !has("ForwardAgent=yes") && !has("ForwardAgent=no"));
        int forwards = 0;
        for (const auto& a : t->argv)
            if (a.rfind("ForwardAgent=", 0) == 0) ++forwards;
        CHECK_EQ(forwards, 1);
        // No step is given an SSH_ variable: the login's agent (SSH_AUTH_SOCK=/login/agent in the binding) and any
        // other agent are unreachable, so the only agent ssh can forward is the call's, which holds ID_STELLA alone.
        for (const auto& step : p.steps) {
            for (const auto& e : step.environment) {
                CHECK(e.rfind("SSH_", 0) != 0);
                CHECK(!contains(e, "/login/agent"));
            }
            for (const auto& a : step.argv) CHECK(!contains(a, "/login/agent"));
        }
    }
    // unix_user is the login.
    auto p = aiPlan(req("run", "hetzner1", "uptime"), "stella", "stella-ai", why);
    CHECK(why.empty() && transfer(p) && contains(transfer(p)->argv.back(), "uptime"));
    if (transfer(p)) {
        const auto& argv = transfer(p)->argv;
        CHECK(std::find(argv.begin(), argv.end(), "User=stella-ai") != argv.end());
    }
    // The refused logins, whatever the target's user said: glenn, nova, root and the person's own.
    for (const char* user : {"glenn", "nova", "root"}) {
        p = aiPlan(req("run", "hetzner1", "uptime"), "stella", user, why);
        CHECK(p.steps.empty() && contains(why, "never logs in as"));
        p = aiPlan(req("run", "hetzner1", "uptime"), user, "", why);
        CHECK(p.steps.empty() && contains(why, "never logs in as"));
    }
    p = aiSshCallPlan(req("run", "hetzner1", "uptime"), aiSshCaller("stella", "person"), "person", kHetzner,
        kServerKey, kFolder, why);
    CHECK(p.steps.empty() && contains(why, "the person"));
    // A caller with no key name is no plan.
    p = aiPlan(req("run", "hetzner1", "uptime"), "Bad Name", "stella", why);
    CHECK(p.steps.empty() && contains(why, "no name"));
    // The local machine is a host like any other on this path: the target the policy gives is used as it is.
    p = aiPlan(req("run", "studio", "uptime"), "stella", "", why, {"studio", "100.76.29.55", "glenn", "studio"});
    CHECK(why.empty() && transfer(p) != nullptr);
    if (transfer(p)) {
        const auto& argv = transfer(p)->argv;
        CHECK(std::find(argv.begin(), argv.end(), "User=stella") != argv.end());
        CHECK(std::find(argv.begin(), argv.end(), "100.76.29.55") != argv.end());
    }
    // A key flag that could be read as an option is refused.
    auto key = kServerKey;
    key.seat = "-x";
    p = aiSshCallPlan(req("run", "hetzner1", "uptime"), aiSshCaller("stella", ""), "glenn", kHetzner, key, kFolder,
        why);
    CHECK(p.steps.empty() && contains(why, "plain values"));
}

// --- one call's life through a world that runs nothing (models/SshCall.tla) -----------------------------------------

struct FakeWorld final : SshWorld {
    std::vector<std::string> calls;
    std::string failAt;          // the call that fails: folder, known, agent, key, public-key, stage, deliver
    bool agentStartsThenFails = false;
    int transferExit = 0;
    bool transferStarts = true;
    std::string output = "hello\n";
    bool makeFolder(const std::string&, std::string& why) override {
        calls.push_back("folder");
        if (failAt == "folder") why = "no room";
        return failAt != "folder";
    }
    bool placeKnownHosts(const std::string&, std::string& why) override {
        calls.push_back("known");
        if (failAt == "known") why = "no known_hosts";
        return failAt != "known";
    }
    bool startAgent(const SshStep& step, const std::string&, bool& started, std::string& why) override {
        calls.push_back("agent");
        CHECK(step.kind == SshStep::Kind::StartAgent);
        started = failAt != "agent" || agentStartsThenFails;
        if (failAt == "agent") why = "no socket";
        return failAt != "agent";
    }
    SshRun run(const SshStep& step, const std::string&, int, std::size_t) override {
        SshRun r;
        r.started = true;
        r.exit = 0;
        if (step.kind == SshStep::Kind::LoadKey) {
            calls.push_back("key");
            if (failAt == "key") r.exit = 125, r.output = "exec refused";
        } else if (step.kind == SshStep::Kind::ReadPublicKey) {
            calls.push_back("public-key");
            if (failAt == "public-key") r.exit = 1;
        } else {
            calls.push_back("transfer");
            r.started = transferStarts;
            r.exit = transferStarts ? transferExit : -1;
            r.output = output;
        }
        return r;
    }
    void stopAgent() override { calls.push_back("stop"); }
    bool stage(const std::string&, const std::string&, const std::string&, std::string& why) override {
        calls.push_back("stage");
        if (failAt == "stage") why = "outside";
        return failAt != "stage";
    }
    bool deliver(const std::string&, const std::string&, const std::string&, const std::string&,
        std::string& why) override {
        calls.push_back("deliver");
        if (failAt == "deliver") why = "a link";
        return failAt != "deliver";
    }
    void removeFolder(const std::string&) override { calls.push_back("remove"); }
};

void run_call() {
    std::string why;
    using V = std::vector<std::string>;
    const auto go = [&](const SshRequest& q, FakeWorld& w) {
        const auto p = aiPlan(q, "stella", "", why);
        CHECK(why.empty());
        return runSshCall(p, q, kFolder, "/Users/stella/work", w);
    };
    // The whole life, in order, for each action.
    {
        FakeWorld w;
        const auto o = go(req("run", "hetzner1", "uptime"), w);
        CHECK_EQ(w.calls, (V{"folder", "known", "agent", "key", "public-key", "transfer", "stop", "remove"}));
        CHECK(o.transferred && o.exit == 0 && o.why.empty() && o.phase == "done");
        CHECK_EQ(sshReceipt(o), std::string("0 0\nhello\n"));
        CHECK_EQ(sshLogLine("stella", "stella", "hetzner1", "run", &o),
            std::string("nexus ssh: ai=stella login=stella host=hetzner1 action=run result=exit 0"));
    }
    {
        FakeWorld w;
        go(req("copy_to", "hetzner1", "", "a", "/b"), w);
        CHECK_EQ(w.calls, (V{"folder", "known", "agent", "key", "public-key", "stage", "transfer", "stop", "remove"}));
    }
    {
        FakeWorld w;
        go(req("copy_from", "hetzner1", "", "a", "/b"), w);
        CHECK_EQ(w.calls,
            (V{"folder", "known", "agent", "key", "public-key", "transfer", "deliver", "stop", "remove"}));
        // A copy that failed remotely delivers nothing.
        FakeWorld failed;
        failed.transferExit = 1;
        const auto o = go(req("copy_from", "hetzner1", "", "a", "/b"), failed);
        CHECK_EQ(failed.calls, (V{"folder", "known", "agent", "key", "public-key", "transfer", "stop", "remove"}));
        CHECK_EQ(sshReceipt(o), std::string("1 0\nhello\n"));
    }
    // A step that fails: no step after it, and the agent stopped and the folder removed on every path that made it.
    const std::vector<std::pair<std::string, V>> failing = {
        {"folder", V{"folder"}},
        {"known", V{"folder", "known", "stop", "remove"}},
        {"agent", V{"folder", "known", "agent", "stop", "remove"}},
        {"key", V{"folder", "known", "agent", "key", "stop", "remove"}},
        {"public-key", V{"folder", "known", "agent", "key", "public-key", "stop", "remove"}},
        {"stage", V{"folder", "known", "agent", "key", "public-key", "stage", "stop", "remove"}},
    };
    for (const auto& [at, calls] : failing) {
        FakeWorld w;
        w.failAt = at;
        const auto o = go(req(at == "stage" ? "copy_to" : "run", "hetzner1", "uptime", "a", "/b"), w);
        CHECK_EQ(w.calls, calls);
        CHECK(!o.transferred && !o.why.empty() && o.phase == at);
        CHECK(sshReceipt(o).empty());
        CHECK_EQ(sshLogLine("stella", "stella", "hetzner1", "run", &o),
            "nexus ssh: ai=stella login=stella host=hetzner1 action=run result=failed at " + at);
    }
    {
        FakeWorld w;
        w.failAt = "deliver";
        const auto o = go(req("copy_from", "hetzner1", "", "a", "/b"), w);
        CHECK_EQ(w.calls,
            (V{"folder", "known", "agent", "key", "public-key", "transfer", "deliver", "stop", "remove"}));
        CHECK(o.transferred && o.phase == "deliver" && contains(o.why, "a link") && sshReceipt(o).empty());
    }
    {
        FakeWorld w;
        w.transferStarts = false;
        const auto o = go(req("run", "hetzner1", "uptime"), w);
        CHECK_EQ(w.calls, (V{"folder", "known", "agent", "key", "public-key", "transfer", "stop", "remove"}));
        CHECK(!o.transferred && o.phase == "transfer" && sshReceipt(o).empty());
    }
    // The key's error says what nova-secrets said, never the value (there is none in a plan).
    {
        FakeWorld w;
        w.failAt = "key";
        const auto o = go(req("run", "hetzner1", "uptime"), w);
        CHECK(contains(o.why, "exit 125") && contains(o.why, "exec refused"));
    }
    // A timeout and a stop of the server read as such; output is valid UTF-8 in the receipt.
    SshOutcome o;
    o.transferred = true;
    o.timedOut = true;
    o.output = std::string("a\xff" "b\xe2\x82", 5);
    o.truncated = true;
    CHECK_EQ(sshReceipt(o), std::string("timeout 1\na\xEF\xBF\xBD" "b\xEF\xBF\xBD\xEF\xBF\xBD"));
    CHECK_EQ(sshLogLine("stella", "stella", "hetzner1", "run", &o),
        std::string("nexus ssh: ai=stella login=stella host=hetzner1 action=run result=timeout"));
    o.timedOut = false;
    o.cancelled = true;
    CHECK(contains(sshLogLine("stella", "stella", "hetzner1", "run", &o), "result=stopped"));
    CHECK_EQ(sshLogLine("stella", "", "", "run", nullptr),
        std::string("nexus ssh: ai=stella login=- host=- action=run result=refused"));
    CHECK_EQ(validUtf8("plain \xe2\x82\xac \xf0\x9f\x98\x80"), std::string("plain \xe2\x82\xac \xf0\x9f\x98\x80"));
    // An overlong form and a surrogate are no UTF-8: each byte of them is replaced.
    std::string five;
    for (int i = 0; i < 5; ++i) five += "\xEF\xBF\xBD";
    CHECK_EQ(validUtf8(std::string("\xc0\xaf\xed\xa0\x80", 5)), five);
}

const std::map<std::string, std::function<void()>> kUnitGroups = {
    {"ai_call", ai_call},
    {"run_call", run_call},
    {"request", request},
    {"target", target},
    {"plan", planned},
    {"never_login_ssh", never_login_ssh},
    {"ssh_here_text", ssh_here_text},
    {"git", git},
    {"fleet_parse", fleet_parse},
    {"policy_ssh_target", policy_ssh_target},
    {"policy_fleet", policy_fleet},
};

} // namespace

int main(int argc, char** argv) {
    if (argc > 1 && std::string(argv[1]) == "ssh_here_shell") {
        ssh_here_shell();
    } else if (argc > 1) {
        const auto it = kUnitGroups.find(argv[1]);
        if (it == kUnitGroups.end()) {
            std::fprintf(stderr, "ssh_call_test: no group named %s\n", argv[1]);
            return 2;
        }
        it->second();
    } else {
        for (const auto& [name, run] : kUnitGroups) run();
    }
    if (failures != 0) {
        std::fprintf(stderr, "%d check(s) failed\n", failures);
        return 1;
    }
    std::printf("ssh_call_test: ok\n");
    return 0;
}

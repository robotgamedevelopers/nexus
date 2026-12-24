// The cases of v1.0.80's own tests for the two guards, every one, as v1 wrote them:
//   drivers/claude/test/unit/ssh-identity-cases.test.ts kCases (the night of 2026-12-18's commands, and their kin);
//   drivers/claude/test/unit/nexus-kill.test.ts (that night's process table, cut down).
// Hosts, addresses and the person's name are made up here (the tailnet is tail0.ts.net, the address 192.0.2.142, the
// person's key id_person and person-pq); each case is otherwise v1's text, refused or let through as v1 decides, with
// v1's own expectation of the words (`says`, an ECMAScript expression, checked against the Starlark words by
// guards_words_test) and the reason codes v2 gives (`chain`, outermost first, checked by guards_test).
#pragma once

#include <cstdint>
#include <string>
#include <vector>

#include "nexus_kill.h"

namespace guards_cases {

inline const char* const kHome = "/Users/p";
inline const char* const kCwd = "/Users/p/NexusWorkspaces/rowan";

#define GUARDS_GIT_SSH                                                                                                 \
    "ssh -F /dev/null -i $HOME/.ssh/rowan-pq -o IdentitiesOnly=yes -o IdentityAgent=none "                             \
    "-o UserKnownHostsFile=$HOME/.ssh/nova-fleet.known_hosts"

struct SshCase {
    const char* command;
    bool refused;
    const char* chain;  // the reason codes joined by '/', or "" for a command let through
    const char* says;   // v1's expectation of the words, or nullptr where v1 had none
};

inline const std::vector<SshCase>& ssh_cases() {
    static const std::vector<SshCase> k{
        // The incident, and its neighbours that night.
        {"ssh -F /dev/null -o UserKnownHostsFile=/tmp/gw-known -o ConnectTimeout=8 -v -o BatchMode=yes root@192.0.2.142 "
         "true 2>&1 | grep -iE 'remote software|kex: algorithm|server_sig|pubkey' | head -5",
         true, "no_key", "names no key"},
        {"ssh -v -F /dev/null root@192.0.2.142", true, "no_key", "names no key"},
        {"cut -d' ' -f1 ~/.ssh/rowan-pq.pub ~/.ssh/rowan.pub; ssh -F /dev/null -o IdentitiesOnly=yes -o IdentityAgent=none "
         "-o UserKnownHostsFile=/tmp/gw-known -o ConnectTimeout=10 -o BatchMode=yes -o PreferredAuthentications=none "
         "root@192.0.2.142 2>&1 | tail -2; ssh -V 2>&1",
         true, "no_key", "names no key"},
        {"ssh -F /dev/null -i $HOME/.ssh/rowan-pq -o IdentitiesOnly=yes -o IdentityAgent=none -o UserKnownHostsFile=/tmp/gw-known "
         "-o StrictHostKeyChecking=accept-new -o ConnectTimeout=10 root@192.0.2.142 'hostname; uname -r; nproc' 2>&1 "
         "| head -20; ssh-keygen -lf /tmp/gw-known 2>/dev/null | head -3",
         false, "", nullptr},
        {"ls -la ~/.ssh/ 2>/dev/null | grep -E 'rowan' ; ssh -F /dev/null -i $HOME/.ssh/rowan -o IdentitiesOnly=yes "
         "-o IdentityAgent=none -o UserKnownHostsFile=/tmp/gw-known -o ConnectTimeout=10 -o BatchMode=yes "
         "root@192.0.2.142 'hostname' 2>&1 | head -12",
         false, "", nullptr},
        // Plain fleet ssh, compliant.
        {"ssh -F /dev/null -i ~/.ssh/rowan-pq -o IdentitiesOnly=yes -o ConnectTimeout=15 root@amd-2.tail0.ts.net "
         "'hostname; uptime; nproc'",
         false, "", nullptr},
        {"sleep 240; ssh -F /dev/null -i ~/.ssh/rowan-pq -o IdentitiesOnly=yes root@amd-2.tail0.ts.net 'cat /root/x'", false,
         "", nullptr},
        {"for i in $(seq 1 50); do sleep 60; s=$(ssh -F /dev/null -i ~/.ssh/rowan-pq -o IdentitiesOnly=yes "
         "root@amd-2.tail0.ts.net 'cat /tmp/fc-rev4/83765c695.status 2>/dev/null'); [ -n \"$s\" ] && { echo \"$s\"; "
         "break; }; done",
         false, "", nullptr},
        {"scp -q -F /dev/null -i ~/.ssh/rowan-pq -o IdentitiesOnly=yes -o IdentityAgent=none /tmp/galaxy-now.png "
         "root@amd-1.tail0.ts.net:/tmp/stella-vg-row/",
         false, "", nullptr},
        // A Host alias from ~/.ssh/config: its IdentityFile lines are offered (id_ed25519 among them).
        {"ssh -o ForwardAgent=no -o BatchMode=yes amd-2 'hostname; nproc'", true, "reads_ssh_config", R"(~/\.ssh/config)"},
        {"scp -q /tmp/rowan-walkdirs.bundle amd-2:/tmp/ && ssh -o BatchMode=yes amd-2 'ls'", true, "reads_ssh_config",
         R"(~/\.ssh/config)"},
        {"ssh -i ~/.ssh/rowan -o IdentitiesOnly=yes -o BatchMode=yes nova@git-mas.tail0.ts.net 'hostname'", true,
         "reads_ssh_config", "no -F /dev/null"},
        // The person's keys, by name or by a key not on the list.
        {"ssh -F /dev/null -i ~/.ssh/id_ed25519 -o IdentitiesOnly=yes root@host", true, "key_person",
         R"(person's own keys \(id_\*\))"},
        {"ssh -F /dev/null -i /Users/p/.ssh/id_rsa -o IdentitiesOnly=yes root@host", true, "key_person", R"(id_\*)"},
        {"ssh -F /dev/null -i ~/.ssh/person-pq -o IdentitiesOnly=yes root@host", true, "key_not_allowed",
         "not on the allow list"},
        {"ssh -F /dev/null -o IdentityFile=~/.ssh/id_person -o IdentitiesOnly=yes root@host", true, "key_person", R"(id_\*)"},
        {"ssh -F /dev/null -i ~/.ssh/rowan-pq -i ~/.ssh/id_ed25519 -o IdentitiesOnly=yes root@host", true, "key_person",
         R"(id_\*)"},
        {"ssh -F /dev/null -i ~/.ssh/nexus-ai-login/stella-pq -oIdentitiesOnly=yes stella@host", false, "", nullptr},
        {"ssh -F/dev/null -i$HOME/.ssh/nexus-git-mas/emma -o \"IdentitiesOnly yes\" git@host", false, "", nullptr},
        {"ssh -F /dev/null -i ~/.ssh/fleet-recovery -p 2022 -o IdentitiesOnly=yes root@host", false, "", nullptr},
        {"ssh -F /dev/null -i /tmp/fleet-vms/id -o IdentitiesOnly=yes root@vm", false, "", nullptr},  // a key outside ~/.ssh
        {"ssh -F /dev/null -i ~/.ssh/rowan-pq root@host", true, "no_identities_only", "IdentitiesOnly=yes"},
        {"ssh -F /dev/null -i ~/.ssh/rowan-pq -o IdentitiesOnly=no root@host", true, "no_identities_only", "IdentitiesOnly=yes"},
        {"ssh -F ~/.ssh/config -i ~/.ssh/rowan-pq -o IdentitiesOnly=yes root@host", true, "reads_config", "not -F /dev/null"},
        // Agent forwarding, outright.
        {"ssh -A -F /dev/null -i ~/.ssh/rowan-pq -o IdentitiesOnly=yes root@host", true, "agent_flag", "-A"},
        {"ssh -tA -F /dev/null -i ~/.ssh/rowan-pq -o IdentitiesOnly=yes root@host", true, "agent_flag", "-A"},
        {"ssh -F /dev/null -i ~/.ssh/rowan-pq -o IdentitiesOnly=yes -o ForwardAgent=yes root@host", true, "agent_option",
         "ForwardAgent yes"},
        {"ssh -F /dev/null -i ~/.ssh/rowan-pq -o IdentitiesOnly=yes -o ForwardAgent=no root@host", false, "", nullptr},
        {"ssh -F /dev/null -i ~/.ssh/rowan-pq -o IdentitiesOnly=yes -J root@jump root@host", true, "jump_flag", "-J"},
        // Nothing connects: the configuration, the version.
        {"ssh -G git-robot.tail0.ts.net 2>/dev/null | grep -i -E '^(identityfile|identitiesonly|user) ' | head -8", false, "",
         nullptr},
        {"ssh -V", false, "", nullptr},
        {"command -v ssh; ssh -V; ssh", false, "", nullptr},
        {"cp a b; scp a b", false, "", nullptr},
        // A here-document's body is text, backquotes and all; a refspec is not a URL.
        {"cat > /tmp/note.md <<'EOF'\nRan `ssh root@host` by mistake.\nEOF\ngit add /tmp/note.md", false, "", nullptr},
        {"git push -q ../r.git HEAD:refs/heads/main", false, "", nullptr},
        // What runs on the other machine is that machine's.
        {"ssh -F /dev/null -i ~/.ssh/rowan-pq -o IdentitiesOnly=yes root@amd-3 'runuser -u nova -- ssh -G amd-2 >/dev/null'",
         false, "", nullptr},
        // Variables and zsh arrays the line sets are read; ones it does not are refused for an ssh.
        {"P=/x; S=\"ssh -F /dev/null -i $HOME/.ssh/rowan-pq -o IdentitiesOnly=yes -o BatchMode=yes\"; $S root@amd-3.tail0.ts.net "
         "'runuser -u nova -- ssh -G amd-2.tail0.ts.net >/dev/null; echo \"rc=$?\"'",
         false, "", nullptr},
        {"P=/x; S=(ssh -F /dev/null -i $HOME/.ssh/rowan-pq -o IdentitiesOnly=yes -o BatchMode=yes); \"${S[@]}\" "
         "root@amd-3.tail0.ts.net 'echo ok'",
         false, "", nullptr},
        {"S=(ssh -F /dev/null -o BatchMode=yes); \"${S[@]}\" root@amd-3 true", true, "no_key", "names no key"},
        {"\"${S[@]}\" root@amd-3.tail0.ts.net true", true, "program_unset", "variable the command does not set"},
        {"$SSH root@host true", true, "program_unset", "variable the command does not set"},
        {"ssh -F /dev/null -i ~/.ssh/rowan-pq -o IdentitiesOnly=yes $OPTS root@host", true, "argument_unset",
         "could carry another key"},
        {"ssh -F /dev/null -i $K -o IdentitiesOnly=yes root@host", true, "argument_unset", "cannot be proven"},
        {"ssh -F /dev/null -i ~/.ssh/rowan-pq -o IdentitiesOnly=yes root@host ls $DIR", false, "", nullptr},  // the remote's words
        {"K=~/.ssh/rowan-pq; ssh -F /dev/null -i $K -o IdentitiesOnly=yes root@host", false, "", nullptr},
        {"for h in amd-1 amd-2; do ssh -F /dev/null -i ~/.ssh/rowan-pq -o IdentitiesOnly=yes root@$h.tail0.ts.net uptime; done",
         false, "", nullptr},
        {"for h in amd-1 amd-2; do ssh -F /dev/null -i ~/.ssh/rowan-pq -o IdentitiesOnly=yes $h uptime; done", false, "",
         nullptr},
        {"\"$PY\" script.py; $GIT_BIN status", false, "", nullptr},
        // cd, pipes, substitutions, env prefixes, shells.
        {"cd /tmp && ssh -F /dev/null -i ~/.ssh/rowan-pq -o IdentitiesOnly=yes root@host ls | head", false, "", nullptr},
        {"cd ~/.ssh && ssh -F /dev/null -i id_ed25519 -o IdentitiesOnly=yes root@host", true, "key_person", R"(id_\*)"},
        {"echo \"$(ssh root@host hostname)\"", true, "reads_ssh_config", R"(~/\.ssh/config)"},
        {"echo `ssh -F /dev/null root@host hostname`", true, "no_key", "names no key"},
        {"sudo -u nova ssh root@host", true, "reads_ssh_config", nullptr},
        {"timeout 30 ssh root@host true", true, "reads_ssh_config", nullptr},
        {"nice -n 19 ssh root@host true", true, "reads_ssh_config", nullptr},
        {"bash -c \"ssh root@host true\"", true, "reads_ssh_config", nullptr},
        {"eval ssh root@host true", true, "reads_ssh_config", nullptr},
        {"env FOO=1 ssh -F /dev/null -i ~/.ssh/rowan -o IdentitiesOnly=yes root@host true", false, "", nullptr},
        // rsync.
        {"rsync -a $A/node_modules/ $R/drivers/claude/node_modules/", false, "", nullptr},
        {"rsync -az ./out/ root@amd-2:/tmp/out/", true, "rsync_default", "rsync's default ssh"},
        {"rsync -az -e \"ssh -F /dev/null -i ~/.ssh/rowan-pq -o IdentitiesOnly=yes\" ./out/ root@amd-2:/tmp/out/", false, "",
         nullptr},
        {"rsync -avze \"ssh -i ~/.ssh/id_ed25519\" ./out/ root@amd-2:/tmp/out/", true, "text/reads_ssh_config", nullptr},
        {"rsync --rsh=\"ssh -F /dev/null -i ~/.ssh/rowan -o IdentitiesOnly=yes\" a host:b", false, "", nullptr},
        {"rsync -a rsync://mirror/x ./x; rsync -a host::module/x ./x", false, "", nullptr},
        // git: compliant GIT_SSH_COMMAND or core.sshCommand, as the night's commands spelled them.
        {"cd /tmp/vgl/virtualgo && GIT_CONFIG_GLOBAL=/dev/null GIT_SSH_COMMAND=\"" GUARDS_GIT_SSH "\" timeout 100 git fetch -q "
         "origin stella/vg-native-x",
         false, "", nullptr},
        {"export GIT_CONFIG_GLOBAL=/dev/null GIT_SSH_COMMAND=\"" GUARDS_GIT_SSH "\"\nset -e; W=/tmp/w; cd $W\ngit -C vg.git fetch -q "
         "--filter=blob:none git@git-robot.tail0.ts.net:robotgamedevelopers/virtualgo.git emma/x 2>&1 | tail -2",
         false, "", nullptr},
        {"cd /tmp && rm -rf sov-oom && GIT_CONFIG_GLOBAL=/dev/null git -c core.sshCommand=\"ssh -F /dev/null -i "
         "$HOME/.ssh/rowan-pq -o IdentitiesOnly=yes\" clone -q --depth 3 -b rowan/x git@git-mas.tail0.ts.net:"
         "mas-bandwidth/sovereign.git sov-oom",
         false, "", nullptr},
        {"GIT_CONFIG_GLOBAL=/dev/null git -c core.sshCommand=\"ssh -F /dev/null -i $HOME/.ssh/rowan-pq -o IdentitiesOnly=yes\" "
         "push -q origin main 2>&1 | tail -3; git status -sb | head -1",
         false, "", nullptr},
        // git that night without -F /dev/null: ~/.ssh/config's Host block names id_ed25519 beside -i.
        {"cd /tmp/d && GIT_SSH_COMMAND='ssh -i ~/.ssh/rowan -o IdentitiesOnly=yes -o BatchMode=yes' git push "
         "git@git-mas.tail0.ts.net:mas-bandwidth/delta.git rowan/x",
         true, "git_and/text/reads_ssh_config", R"(GIT_SSH_COMMAND: it reads ~/\.ssh/config)"},
        {"git fetch origin", true, "git_no_command", "remote by name"},
        {"git push", true, "git_no_command", "remote by name"},
        {"git -C /tmp/r pull --rebase", true, "git_no_command", "remote by name"},
        {"git clone git@github.com:robotgamedevelopers/nexus.git", true, "git_no_command", "over ssh"},
        {"git ls-remote ssh://git@host/x.git", true, "git_no_command", "over ssh"},
        {"git submodule update --init", true, "git_no_command", nullptr},
        {"git remote update", true, "git_no_command", nullptr},
        {"GIT_SSH_COMMAND=\"ssh -i ~/.ssh/id_ed25519\" git fetch origin", true, "git_and/text/reads_ssh_config", R"(id_\*)"},
        {"GIT_SSH_COMMAND=\"$S\" git fetch origin", true, "git_and/text_unset", "does not set"},
        {"GIT_SSH_COMMAND='ssh -F /dev/null -i ~/.ssh/rowan -o IdentitiesOnly=yes'; git fetch origin", true, "git_no_command",
         "no GIT_SSH_COMMAND"},
        {"git fetch /tmp/fc-rev4.bundle main; git clone ../other x; git fetch https://example.com/x.git", false, "", nullptr},
        {"git status && git log --oneline -3 && git commit -m \"ssh -A root@host\" && git remote -v && git diff", false, "",
         nullptr},
        {"git bundle create /tmp/x.bundle main && git worktree add ../w origin/main", false, "", nullptr},
    };
    return k;
}

/** v1's server, its driver (in v2, the server starts the harness itself: the driver row stands for any service). */
inline constexpr std::int64_t kServer = 76322;
inline constexpr std::int64_t kDriver = 22170;
inline constexpr std::int64_t kHarness = 22200;
inline const char* const kHost = "git-mas.tail0.ts.net";

/** v1's table: the server, two drivers whose command lines name the host, the admin's harness and its own hung git. */
inline std::vector<nexus::guards::ProcRow> proc_table() {
    const std::string host = kHost;
    return {
        {1, 0, "launchd", "/sbin/launchd"},
        {76248, 1, "nexus-server", "/Users/p/.local/bin/nexus-server supervise --launchd"},
        {kServer, 76248, "nexus-server", "/Users/p/.nexus/server/builds/b/bin/nexus-server serve"},
        {50105, kServer, "Python",
         "/Library/Frameworks/Python.framework/Versions/3.13/Resources/Python.app/Contents/MacOS/Python -I -m "
         "nexus_rpc.driver codex --account codex-space --git-host {\"alias\":\"git-mas-stella\",\"host\":\"" + host +
             "\",\"port\":22}"},
        {36590, 50105, "codex", "/Users/p/.nexus/server/harness-binaries/codex app-server"},
        {94240, kServer, "Python", "Python -I -m nexus_rpc.driver antigravity --git-host {\"alias\":\"git-mas-emma\",\"host\":\"" +
                                       host + "\"}"},
        {61544, kServer, "nova-bus", "/Users/p/.local/bin/nova-bus hook --as stella"},
        {kDriver, kServer, "node", "/Users/p/.nexus/studio-recovery/bin/node main.js --account next"},
        {kHarness, kDriver, "claude", "claude --output-format stream-json"},
        {23000, kHarness, "zsh", "/bin/zsh -c git clone"},
        {2781, 23000, "git", "git clone -q --no-checkout git@" + host + ":mas-bandwidth/sovereign.git"},
        {1620, 2781, "ssh", "ssh -i /Users/p/.ssh/rowan-pq git@" + host + " git-upload-pack"},
        {9000, 1, "Finder", "/System/Library/CoreServices/Finder.app/Contents/MacOS/Finder"},
    };
}

}  // namespace guards_cases

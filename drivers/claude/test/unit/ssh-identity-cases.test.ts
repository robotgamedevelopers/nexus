// An AI never offers the person's own SSH keys (src/ssh-identity.ts). 2026-12-18: an admin AI's
// `ssh -F /dev/null -o UserKnownHostsFile=/tmp/gw-known -o ConnectTimeout=8 -v -o BatchMode=yes root@138.199.242.142 true`
// named no key, so ssh offered the person's ~/.ssh/id_* to a new host. The table is that night's commands from the
// admin's own sessions (hosts and paths as they were), each refused or let through; nothing is run.

import assert from 'node:assert/strict';
import { test } from 'node:test';

import { kDefaultSshAllow, sshAllowList, sshIdentityRefusal } from '../../src/ssh-identity.js';
import { rootHooks } from '../../src/wall.js';

const kHome = '/Users/p';
const kCwd = '/Users/p/NexusWorkspaces/rowan';
const refusal = (command: string, allow: readonly string[] = kDefaultSshAllow): string | undefined =>
    sshIdentityRefusal(command, kCwd, kHome, () => allow);

const kGitSsh = 'ssh -F /dev/null -i $HOME/.ssh/rowan-pq -o IdentitiesOnly=yes -o IdentityAgent=none '
    + '-o UserKnownHostsFile=$HOME/.ssh/nova-fleet.known_hosts';

/** [command, refused?, what the reason says]. */
const kCases: [string, boolean, RegExp?][] = [
    // The incident, and its neighbours that night.
    ['ssh -F /dev/null -o UserKnownHostsFile=/tmp/gw-known -o ConnectTimeout=8 -v -o BatchMode=yes root@138.199.242.142 '
        + 'true 2>&1 | grep -iE \'remote software|kex: algorithm|server_sig|pubkey\' | head -5', true, /names no key/],
    ['ssh -v -F /dev/null root@138.199.242.142', true, /names no key/],
    ['cut -d\' \' -f1 ~/.ssh/rowan-pq.pub ~/.ssh/rowan.pub; ssh -F /dev/null -o IdentitiesOnly=yes -o IdentityAgent=none '
        + '-o UserKnownHostsFile=/tmp/gw-known -o ConnectTimeout=10 -o BatchMode=yes -o PreferredAuthentications=none '
        + 'root@138.199.242.142 2>&1 | tail -2; ssh -V 2>&1', true, /names no key/],
    ['ssh -F /dev/null -i $HOME/.ssh/rowan-pq -o IdentitiesOnly=yes -o IdentityAgent=none -o UserKnownHostsFile=/tmp/gw-known '
        + '-o StrictHostKeyChecking=accept-new -o ConnectTimeout=10 root@138.199.242.142 \'hostname; uname -r; nproc\' 2>&1 '
        + '| head -20; ssh-keygen -lf /tmp/gw-known 2>/dev/null | head -3', false],
    ['ls -la ~/.ssh/ 2>/dev/null | grep -E \'rowan\' ; ssh -F /dev/null -i $HOME/.ssh/rowan -o IdentitiesOnly=yes '
        + '-o IdentityAgent=none -o UserKnownHostsFile=/tmp/gw-known -o ConnectTimeout=10 -o BatchMode=yes '
        + 'root@138.199.242.142 \'hostname\' 2>&1 | head -12', false],
    // Plain fleet ssh, compliant.
    ['ssh -F /dev/null -i ~/.ssh/rowan-pq -o IdentitiesOnly=yes -o ConnectTimeout=15 root@amd-2.tailbd3740.ts.net '
        + '\'hostname; uptime; nproc\'', false],
    ['sleep 240; ssh -F /dev/null -i ~/.ssh/rowan-pq -o IdentitiesOnly=yes root@amd-2.tailbd3740.ts.net \'cat /root/x\'', false],
    ['for i in $(seq 1 50); do sleep 60; s=$(ssh -F /dev/null -i ~/.ssh/rowan-pq -o IdentitiesOnly=yes '
        + 'root@amd-2.tailbd3740.ts.net \'cat /tmp/fc-rev4/83765c695.status 2>/dev/null\'); [ -n "$s" ] && { echo "$s"; '
        + 'break; }; done', false],
    ['scp -q -F /dev/null -i ~/.ssh/rowan-pq -o IdentitiesOnly=yes -o IdentityAgent=none /tmp/galaxy-now.png '
        + 'root@amd-1.tailbd3740.ts.net:/tmp/stella-vg-row/', false],
    // A Host alias from ~/.ssh/config: its IdentityFile lines are offered (id_ed25519 among them).
    ['ssh -o ForwardAgent=no -o BatchMode=yes amd-2 \'hostname; nproc\'', true, /~\/\.ssh\/config/],
    ['scp -q /tmp/rowan-walkdirs.bundle amd-2:/tmp/ && ssh -o BatchMode=yes amd-2 \'ls\'', true, /~\/\.ssh\/config/],
    ['ssh -i ~/.ssh/rowan -o IdentitiesOnly=yes -o BatchMode=yes nova@git-mas.tailbd3740.ts.net \'hostname\'', true,
        /no -F \/dev\/null/],
    // The person's keys, by name or by a key not on the list.
    ['ssh -F /dev/null -i ~/.ssh/id_ed25519 -o IdentitiesOnly=yes root@host', true, /person's own keys \(id_\*\)/],
    ['ssh -F /dev/null -i /Users/p/.ssh/id_rsa -o IdentitiesOnly=yes root@host', true, /id_\*/],
    ['ssh -F /dev/null -i ~/.ssh/glenn-pq -o IdentitiesOnly=yes root@host', true, /not on the allow list/],
    ['ssh -F /dev/null -o IdentityFile=~/.ssh/id_glenn -o IdentitiesOnly=yes root@host', true, /id_\*/],
    ['ssh -F /dev/null -i ~/.ssh/rowan-pq -i ~/.ssh/id_ed25519 -o IdentitiesOnly=yes root@host', true, /id_\*/],
    ['ssh -F /dev/null -i ~/.ssh/nexus-ai-login/stella-pq -oIdentitiesOnly=yes stella@host', false],
    ['ssh -F/dev/null -i$HOME/.ssh/nexus-git-mas/emma -o "IdentitiesOnly yes" git@host', false],
    ['ssh -F /dev/null -i ~/.ssh/fleet-recovery -p 2022 -o IdentitiesOnly=yes root@host', false],
    ['ssh -F /dev/null -i /tmp/fleet-vms/id -o IdentitiesOnly=yes root@vm', false],    // a key outside ~/.ssh
    ['ssh -F /dev/null -i ~/.ssh/rowan-pq root@host', true, /IdentitiesOnly=yes/],
    ['ssh -F /dev/null -i ~/.ssh/rowan-pq -o IdentitiesOnly=no root@host', true, /IdentitiesOnly=yes/],
    ['ssh -F ~/.ssh/config -i ~/.ssh/rowan-pq -o IdentitiesOnly=yes root@host', true, /not -F \/dev\/null/],
    // Agent forwarding, outright.
    ['ssh -A -F /dev/null -i ~/.ssh/rowan-pq -o IdentitiesOnly=yes root@host', true, /-A/],
    ['ssh -tA -F /dev/null -i ~/.ssh/rowan-pq -o IdentitiesOnly=yes root@host', true, /-A/],
    ['ssh -F /dev/null -i ~/.ssh/rowan-pq -o IdentitiesOnly=yes -o ForwardAgent=yes root@host', true, /ForwardAgent yes/],
    ['ssh -F /dev/null -i ~/.ssh/rowan-pq -o IdentitiesOnly=yes -o ForwardAgent=no root@host', false],
    ['ssh -F /dev/null -i ~/.ssh/rowan-pq -o IdentitiesOnly=yes -J root@jump root@host', true, /-J/],
    // Nothing connects: the configuration, the version.
    ['ssh -G git-robot.tailbd3740.ts.net 2>/dev/null | grep -i -E \'^(identityfile|identitiesonly|user) \' | head -8', false],
    ['ssh -V', false],
    ['command -v ssh; ssh -V; ssh', false],
    ['cp a b; scp a b', false],
    // A here-document's body is text, backquotes and all; a refspec is not a URL.
    ['cat > /tmp/note.md <<\'EOF\'\nRan `ssh root@host` by mistake.\nEOF\ngit add /tmp/note.md', false],
    ['git push -q ../r.git HEAD:refs/heads/main', false],
    // What runs on the other machine is that machine's.
    ['ssh -F /dev/null -i ~/.ssh/rowan-pq -o IdentitiesOnly=yes root@amd-3 \'runuser -u nova -- ssh -G amd-2 >/dev/null\'',
        false],
    // Variables and zsh arrays the line sets are read; ones it does not are refused for an ssh.
    ['P=/x; S="ssh -F /dev/null -i $HOME/.ssh/rowan-pq -o IdentitiesOnly=yes -o BatchMode=yes"; $S root@amd-3.tailbd3740.ts.net '
        + '\'runuser -u nova -- ssh -G amd-2.tailbd3740.ts.net >/dev/null; echo "rc=$?"\'', false],
    ['P=/x; S=(ssh -F /dev/null -i $HOME/.ssh/rowan-pq -o IdentitiesOnly=yes -o BatchMode=yes); "${S[@]}" '
        + 'root@amd-3.tailbd3740.ts.net \'echo ok\'', false],
    ['S=(ssh -F /dev/null -o BatchMode=yes); "${S[@]}" root@amd-3 true', true, /names no key/],
    ['"${S[@]}" root@amd-3.tailbd3740.ts.net true', true, /variable the command does not set/],
    ['$SSH root@host true', true, /variable the command does not set/],
    ['ssh -F /dev/null -i ~/.ssh/rowan-pq -o IdentitiesOnly=yes $OPTS root@host', true, /could carry another key/],
    ['ssh -F /dev/null -i $K -o IdentitiesOnly=yes root@host', true, /cannot be proven/],
    ['ssh -F /dev/null -i ~/.ssh/rowan-pq -o IdentitiesOnly=yes root@host ls $DIR', false],   // the remote's words
    ['K=~/.ssh/rowan-pq; ssh -F /dev/null -i $K -o IdentitiesOnly=yes root@host', false],
    ['for h in amd-1 amd-2; do ssh -F /dev/null -i ~/.ssh/rowan-pq -o IdentitiesOnly=yes root@$h.tailbd3740.ts.net uptime; done',
        false],
    ['for h in amd-1 amd-2; do ssh -F /dev/null -i ~/.ssh/rowan-pq -o IdentitiesOnly=yes $h uptime; done', false],
    ['"$PY" script.py; $GIT_BIN status', false],
    // cd, pipes, substitutions, env prefixes, shells.
    ['cd /tmp && ssh -F /dev/null -i ~/.ssh/rowan-pq -o IdentitiesOnly=yes root@host ls | head', false],
    ['cd ~/.ssh && ssh -F /dev/null -i id_ed25519 -o IdentitiesOnly=yes root@host', true, /id_\*/],
    ['echo "$(ssh root@host hostname)"', true, /~\/\.ssh\/config/],
    ['echo `ssh -F /dev/null root@host hostname`', true, /names no key/],
    ['sudo -u nova ssh root@host', true],
    ['timeout 30 ssh root@host true', true],
    ['nice -n 19 ssh root@host true', true],
    ['bash -c "ssh root@host true"', true],
    ['eval ssh root@host true', true],
    ['env FOO=1 ssh -F /dev/null -i ~/.ssh/rowan -o IdentitiesOnly=yes root@host true', false],
    // rsync.
    ['rsync -a $A/node_modules/ $R/drivers/claude/node_modules/', false],
    ['rsync -az ./out/ root@amd-2:/tmp/out/', true, /rsync's default ssh/],
    ['rsync -az -e "ssh -F /dev/null -i ~/.ssh/rowan-pq -o IdentitiesOnly=yes" ./out/ root@amd-2:/tmp/out/', false],
    ['rsync -avze "ssh -i ~/.ssh/id_ed25519" ./out/ root@amd-2:/tmp/out/', true],
    ['rsync --rsh="ssh -F /dev/null -i ~/.ssh/rowan -o IdentitiesOnly=yes" a host:b', false],
    ['rsync -a rsync://mirror/x ./x; rsync -a host::module/x ./x', false],
    // git: compliant GIT_SSH_COMMAND or core.sshCommand, as the night's commands spelled them.
    [`cd /tmp/vgl/virtualgo && GIT_CONFIG_GLOBAL=/dev/null GIT_SSH_COMMAND="${kGitSsh}" timeout 100 git fetch -q origin `
        + 'stella/vg-native-x', false],
    [`export GIT_CONFIG_GLOBAL=/dev/null GIT_SSH_COMMAND="${kGitSsh}"\nset -e; W=/tmp/w; cd $W\ngit -C vg.git fetch -q `
        + '--filter=blob:none git@git-robot.tailbd3740.ts.net:robotgamedevelopers/virtualgo.git emma/x 2>&1 | tail -2', false],
    ['cd /tmp && rm -rf sov-oom && GIT_CONFIG_GLOBAL=/dev/null git -c core.sshCommand="ssh -F /dev/null -i '
        + '$HOME/.ssh/rowan-pq -o IdentitiesOnly=yes" clone -q --depth 3 -b rowan/x git@git-mas.tailbd3740.ts.net:'
        + 'mas-bandwidth/sovereign.git sov-oom', false],
    ['GIT_CONFIG_GLOBAL=/dev/null git -c core.sshCommand="ssh -F /dev/null -i $HOME/.ssh/rowan-pq -o IdentitiesOnly=yes" '
        + 'push -q origin main 2>&1 | tail -3; git status -sb | head -1', false],
    // git that night without -F /dev/null: ~/.ssh/config's Host *.tailbd3740.ts.net names id_ed25519 beside -i.
    ['cd /tmp/d && GIT_SSH_COMMAND=\'ssh -i ~/.ssh/rowan -o IdentitiesOnly=yes -o BatchMode=yes\' git push '
        + 'git@git-mas.tailbd3740.ts.net:mas-bandwidth/delta.git rowan/x', true, /GIT_SSH_COMMAND: it reads ~\/\.ssh\/config/],
    ['git fetch origin', true, /remote by name/],
    ['git push', true, /remote by name/],
    ['git -C /tmp/r pull --rebase', true, /remote by name/],
    ['git clone git@github.com:robotgamedevelopers/nexus.git', true, /over ssh/],
    ['git ls-remote ssh://git@host/x.git', true, /over ssh/],
    ['git submodule update --init', true],
    ['git remote update', true],
    ['GIT_SSH_COMMAND="ssh -i ~/.ssh/id_ed25519" git fetch origin', true, /id_\*/],
    ['GIT_SSH_COMMAND="$S" git fetch origin', true, /does not set/],
    ['GIT_SSH_COMMAND=\'ssh -F /dev/null -i ~/.ssh/rowan -o IdentitiesOnly=yes\'; git fetch origin', true, /no GIT_SSH_COMMAND/],
    ['git fetch /tmp/fc-rev4.bundle main; git clone ../other x; git fetch https://example.com/x.git', false],
    ['git status && git log --oneline -3 && git commit -m "ssh -A root@host" && git remote -v && git diff', false],
    ['git bundle create /tmp/x.bundle main && git worktree add ../w origin/main', false],
];

void test('that night\'s commands: refused when an ssh could offer the person\'s keys, else let through', () => {
    const wrong: string[] = [];
    for (const [command, refused, says] of kCases) {
        const why = refusal(command);
        if ((why !== undefined) !== refused || (says !== undefined && !says.test(why ?? ''))) {
            wrong.push(`${refused ? 'should be refused' : 'should go'}${says ? ` (${String(says)})` : ''}: ${command}\n    ${why ?? ''}`);
        }
    }
    assert.deepEqual(wrong, []);
});

void test('a refusal names the rule and shows a compliant command', () => {
    const why = refusal('ssh -v -F /dev/null root@138.199.242.142') ?? '';
    assert.match(why, /^nexus refuses `ssh -v -F \/dev\/null root@138\.199\.242\.142`/);
    assert.match(why, /never offers the person's own SSH keys/);
    assert.ok(why.includes('`ssh -F /dev/null -i ~/.ssh/rowan-pq -o IdentitiesOnly=yes …`'));
    assert.match(why, /Keys allowed under ~\/\.ssh: rowan-pq, rowan, fleet-recovery, nexus-git-mas\/\*/);
});

void test('the allow list is configuration; id_* is refused whatever it says', () => {
    const narrow = ['nexus-ai-login/*'];
    assert.ok(refusal('ssh -F /dev/null -i ~/.ssh/rowan -o IdentitiesOnly=yes root@h', narrow) !== undefined);
    assert.equal(refusal('ssh -F /dev/null -i ~/.ssh/nexus-ai-login/rowan-pq -o IdentitiesOnly=yes root@h', narrow), undefined);
    assert.ok(refusal('ssh -F /dev/null -i ~/.ssh/id_ed25519 -o IdentitiesOnly=yes root@h', ['*']) !== undefined);
    assert.equal(refusal('ssh -F /dev/null -i ~/.ssh/glenn-pq -o IdentitiesOnly=yes root@h', ['*']), undefined);

    const files = new Map<string, string>();
    const read = (p: string): string => {
        const text = files.get(p);
        if (text === undefined) throw Object.assign(new Error('absent'), { code: 'ENOENT' });
        return text;
    };
    assert.deepEqual(sshAllowList(kHome, read), kDefaultSshAllow);
    files.set('/Users/p/.nexus/server/ssh-identities.json', '{"allow": ["rowan-pq", "nexus-git-mas/*"]}');
    assert.deepEqual(sshAllowList(kHome, read), ['rowan-pq', 'nexus-git-mas/*']);
    files.set('/Users/p/.nexus/server/ssh-identities.json', '{"allow": ["../id_rsa"]}');
    assert.throws(() => sshAllowList(kHome, read));
    files.set('/Users/p/.nexus/server/ssh-identities.json', 'not json');
    assert.throws(() => sshAllowList(kHome, read));
});

void test('the allow list is read only for a command that could reach ssh', () => {
    let reads = 0;
    const counted = (): readonly string[] => { reads++; return kDefaultSshAllow; };
    assert.equal(sshIdentityRefusal('ls -la && make -j8', kCwd, kHome, counted), undefined);
    assert.equal(reads, 0);
    assert.ok(sshIdentityRefusal('ssh root@h', kCwd, kHome, counted) !== undefined);
    assert.equal(reads, 1);
});

void test('a link to the person\'s key is refused by where it lands', () => {
    const realpath = (p: string): string => p === '/Users/p/.ssh/rowan' ? '/Users/p/.ssh/id_ed25519' : p;
    assert.match(sshIdentityRefusal('ssh -F /dev/null -i ~/.ssh/rowan -o IdentitiesOnly=yes root@h', kCwd, kHome,
        () => kDefaultSshAllow, realpath) ?? '', /id_\*/);
});

void test('the admin\'s hook refuses it, end to end; an allow list that does not read refuses ssh', async () => {
    const ask = async (command: string, allow: () => readonly string[] = () => kDefaultSshAllow):
        Promise<{ hookSpecificOutput?: Partial<Record<string, string>> }> => {
        const hook = rootHooks(kCwd, kHome, (p) => p, () => [], allow).PreToolUse?.[0]?.hooks[0];
        assert.ok(hook !== undefined);
        return await hook({
            hook_event_name: 'PreToolUse', tool_name: 'Bash', tool_input: { command }, cwd: kCwd,
            session_id: 's', transcript_path: '', tool_use_id: 't',
        } as never, 't', { signal: new AbortController().signal }) as { hookSpecificOutput?: Partial<Record<string, string>> };
    };
    const refused = await ask('ssh -v -F /dev/null root@138.199.242.142');
    assert.equal(refused.hookSpecificOutput?.['permissionDecision'], 'deny');
    assert.match(refused.hookSpecificOutput?.['permissionDecisionReason'] ?? '', /names no key/u);
    assert.deepEqual(await ask('ssh -F /dev/null -i ~/.ssh/rowan-pq -o IdentitiesOnly=yes root@h true'), {});
    const broken = await ask('ssh root@h', () => { throw new Error('ssh-identities.json does not read'); });
    assert.match(broken.hookSpecificOutput?.['permissionDecisionReason'] ?? '', /could not check this call/u);
});

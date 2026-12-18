// No kill by pattern reaches nexus's own processes (src/nexus-kill.ts). 2026-12-18: an admin AI's
// `pkill -f "git-mas.tailbd3740.ts.net"`, meant for its own hung clones, matched the --git-host flags on every walled
// AI's driver and ended four of them with SIGTERM. The table below is that night's, cut down: the server, two python
// drivers whose command lines name the host, the admin's own claude driver, its harness and the admin's own hung git.
// The process table is a constant; nothing is signalled or run.

import assert from 'node:assert/strict';
import { test } from 'node:test';

import { nexusKillRefusal, nexusOwnPids, psTable, type ProcRow } from '../../src/nexus-kill.js';
import { rootHooks } from '../../src/wall.js';

const kServer = 76322;
const kSelf = 22170;
const kHost = 'git-mas.tailbd3740.ts.net';

function table(server = kServer, self = kSelf): ProcRow[] {
    return [
        { pid: 1, ppid: 0, name: 'launchd', args: '/sbin/launchd' },
        { pid: 76248, ppid: 1, name: 'nexus-server', args: '/Users/p/.local/bin/nexus-server supervise --launchd' },
        { pid: server, ppid: 76248, name: 'nexus-server', args: '/Users/p/.nexus/server/builds/b/bin/nexus-server serve' },
        { pid: 50105, ppid: server, name: 'Python', args: '/Library/Frameworks/Python.framework/Versions/3.13/Resources/'
            + 'Python.app/Contents/MacOS/Python -I -m nexus_rpc.driver codex --account codex-space --git-host '
            + `{"alias":"git-mas-stella","host":"${kHost}","port":22}` },
        { pid: 36590, ppid: 50105, name: 'codex', args: '/Users/p/.nexus/server/harness-binaries/codex app-server' },
        { pid: 94240, ppid: server, name: 'Python', args: 'Python -I -m nexus_rpc.driver antigravity --git-host '
            + `{"alias":"git-mas-emma","host":"${kHost}"}` },
        { pid: 61544, ppid: server, name: 'nova-bus', args: '/Users/p/.local/bin/nova-bus hook --as stella' },
        { pid: self, ppid: server, name: 'node', args: '/Users/p/.nexus/studio-recovery/bin/node main.js --account next' },
        { pid: 22200, ppid: self, name: 'claude', args: 'claude --output-format stream-json' },
        { pid: 23000, ppid: 22200, name: 'zsh', args: '/bin/zsh -c git clone' },
        { pid: 2781, ppid: 23000, name: 'git', args: `git clone -q --no-checkout git@${kHost}:mas-bandwidth/sovereign.git` },
        { pid: 1620, ppid: 2781, name: 'ssh', args: `ssh -i /Users/p/.ssh/rowan-pq git@${kHost} git-upload-pack` },
        { pid: 9000, ppid: 1, name: 'Finder', args: '/System/Library/CoreServices/Finder.app/Contents/MacOS/Finder' },
    ];
}

const refusal = (command: string): string | undefined => nexusKillRefusal(command, table, kServer, kSelf);

void test('nexus\'s own processes: the server, what it started and below, never the AI\'s own shells', () => {
    const own = nexusOwnPids(table(), kServer, kSelf);
    for (const pid of [kServer, 50105, 36590, 94240, 61544, kSelf, 22200]) assert.ok(own.has(pid), `${pid} is nexus's`);
    for (const pid of [1, 76248, 23000, 2781, 1620, 9000]) assert.ok(!own.has(pid), `${pid} is not nexus's`);
});

void test('the 2026-12-18 pkill is refused, naming the drivers it would have ended', () => {
    const why = refusal(`pkill -f "git clone -q --no-checkout git@git-mas" ; pkill -f "${kHost}" ; sleep 1`);
    assert.ok(why !== undefined);
    assert.match(why, /nexus refuses `pkill -f git-mas\.tailbd3740\.ts\.net`/);
    assert.match(why, /2 of nexus's own processes/);
    assert.match(why, /50105/);
    assert.match(why, /pgrep -fl/);
});

void test('a pattern that matches only the AI\'s own processes goes', () => {
    assert.equal(refusal('pkill -f "git clone -q --no-checkout git@git-mas"'), undefined);
    assert.equal(refusal('pkill git'), undefined);          // by name: ssh, git, zsh are the AI's own here
    assert.equal(refusal('kill 2781 1620'), undefined);
    assert.equal(refusal('kill -9 -- 2781'), undefined);
    assert.equal(refusal('pkill python'), undefined);       // the name is Python: pkill matches case
    assert.equal(refusal('ssh vision pkill -f nexus_rpc'), undefined);  // another machine's
    assert.equal(refusal('echo pkill -f nexus_rpc; git status'), undefined);
});

void test('every way to name a driver is refused', () => {
    for (const command of [
        'pkill -f nexus_rpc.driver',
        'pkill Python',
        'pkill -i python',
        'pkill -x Python',
        'pkill -TERM -f codex-space',
        'sudo pkill -9 -f nova-bus',
        'killall Python',
        'killall -m "^Pyth"',
        'killall nexus-server',
        'kill -TERM 50105',
        'kill -- -94240',
        'kill -TERM -1',
        `kill $(pgrep -f ${kHost})`,
        `pgrep -f "${kHost}" | xargs kill`,
        'pkill claude',                                     // this driver's own harness
    ]) {
        assert.ok(refusal(command) !== undefined, `refused: ${command}`);
    }
    assert.equal(refusal('pkill -x Pyth'), undefined);
    assert.equal(refusal(`pgrep -fl "${kHost}"`), undefined);   // a list alone kills nothing
});

void test('the table is read only for a command that kills', () => {
    let reads = 0;
    const counted = (): ProcRow[] => { reads++; return table(); };
    assert.equal(nexusKillRefusal('git status && ls', counted, kServer, kSelf), undefined);
    assert.equal(reads, 0);
    assert.ok(nexusKillRefusal('pkill Python', counted, kServer, kSelf) !== undefined);
    assert.equal(reads, 1);
});

void test('ps rows are read, names with spaces and command lines apart', () => {
    const rows = psTable((argv) => argv[2] === 'pid=,ucomm='
        ? '    1 launchd\n50105 Python\n  700 Google Chrome He\n'
        : '    1     0 /sbin/launchd\n50105 76322 Python -I -m x --git-host {"a":1}\n  700     1 /Applications/G C.app/x\n'
          + '  800     1 /bin/sleep 9\n');
    assert.deepEqual(rows, [
        { pid: 1, ppid: 0, name: 'launchd', args: '/sbin/launchd' },
        { pid: 50105, ppid: 76322, name: 'Python', args: 'Python -I -m x --git-host {"a":1}' },
        { pid: 700, ppid: 1, name: 'Google Chrome He', args: '/Applications/G C.app/x' },
        { pid: 800, ppid: 1, name: 'sleep', args: '/bin/sleep 9' },
    ]);
});

void test('the admin\'s hook refuses it, end to end', async () => {
    const hook = rootHooks('/home/person/NexusWorkspaces/ai', '/home/person', (p) => p,
        () => table(process.ppid, process.pid)).PreToolUse?.[0]?.hooks[0];
    assert.ok(hook !== undefined);
    const ask = async (command: string): Promise<unknown> => hook({
        hook_event_name: 'PreToolUse', tool_name: 'Bash', tool_input: { command }, cwd: '/home/person/NexusWorkspaces/ai',
        session_id: 's', transcript_path: '', tool_use_id: 't',
    } as never, 't', { signal: new AbortController().signal });
    const refused = await ask(`pkill -f "${kHost}"`) as { hookSpecificOutput?: Partial<Record<string, string>> };
    assert.equal(refused.hookSpecificOutput?.['permissionDecision'], 'deny');
    assert.match(refused.hookSpecificOutput['permissionDecisionReason'] ?? '', /nexus's own processes/u);
    assert.deepEqual(await ask('kill 2781'), {});
});

// The git Claude's harness runs itself at the start of a session, outside the sandbox, recorded with GIT_TRACE: the
// harness Claude binary the SDK ships (what the driver runs when no claude is configured), started in a repository
// with a remote, through the git guard as the driver starts it (wall.ts guardedGitEnv). No network command (fetch,
// push, clone, ls-remote, pull) is among them, and every command is one the guard covers. The session has no login
// (an invalid API key): its start-up git runs before the first request, which fails. A functional test (real
// processes): `npm run test:functional`; skipped where the SDK's binary for this platform is not installed.

import assert from 'node:assert/strict';
import { spawnSync } from 'node:child_process';
import { existsSync, mkdirSync, mkdtempSync, readFileSync, rmSync, writeFileSync } from 'node:fs';
import { createRequire } from 'node:module';
import { tmpdir } from 'node:os';
import { dirname, join } from 'node:path';
import { after, test } from 'node:test';

import { guardedGitEnv, isExecutableFile, pinnedGit } from '../../src/wall.js';

const realGit = pinnedGit(process.platform, isExecutableFile);
/** The claude binary the SDK ships for this platform, or undefined. */
function sdkClaude(): string | undefined {
    const arch = process.arch === 'x64' ? 'x64' : process.arch;
    try {
        const pkg = createRequire(import.meta.url).resolve(`@anthropic-ai/claude-agent-sdk-${process.platform}-${arch}/package.json`);
        const bin = join(dirname(pkg), 'claude');
        return existsSync(bin) ? bin : undefined;
    } catch {
        return undefined;
    }
}
const claude = sdkClaude();
const root = mkdtempSync(join(tmpdir(), 'nexus-session-git-'));
after(() => { rmSync(root, { recursive: true, force: true }); });

/** The git subcommands GIT_TRACE recorded: each process's own command ("trace: built-in: git <cmd>"). */
export function tracedCommands(trace: string): string[] {
    const out: string[] = [];
    for (const line of trace.split('\n')) {
        const m = /trace: (?:built-in|exec|run_command): git (?:-c \S+ |--\S+ |-C \S+ )*'?([a-z][a-z-]*)/.exec(line);
        if (m?.[1] !== undefined) out.push(m[1]);
    }
    return out;
}

const kNetwork = ['fetch', 'push', 'clone', 'ls-remote', 'pull'];

void test('the harness runs no network git at the start of a session', { skip: claude === undefined || realGit === undefined }, () => {
    const home = join(root, 'home');
    const config = join(root, 'claude-config');
    const repo = join(root, 'repo');
    const remote = join(root, 'remote.git');
    for (const d of [home, config, repo]) mkdirSync(d, { recursive: true });
    const git = realGit ?? 'git';
    const base = { PATH: '/usr/bin:/bin', HOME: home, GIT_CONFIG_NOSYSTEM: '1', GIT_CONFIG_GLOBAL: '/dev/null', LC_ALL: 'C' };
    const G = ['-c', 'user.name=t', '-c', 'user.email=t@t', '-c', 'init.defaultBranch=main'];
    assert.equal(spawnSync(git, ['init', '-q', '--bare', remote], { env: base }).status, 0);
    writeFileSync(join(repo, 'a'), 'a\n');
    for (const args of [['init', '-q'], ['add', 'a'], ['commit', '-qm', 'a'], ['remote', 'add', 'origin', `file://${remote}`],
        ['push', '-q', 'origin', 'main'], ['branch', '-q', '--set-upstream-to=origin/main']]) {
        const r = spawnSync(git, [...G, ...args], { cwd: repo, env: base, encoding: 'utf8' });
        assert.equal(r.status, 0, `${args.join(' ')}: ${r.stderr}`);
    }
    writeFileSync(join(repo, 'a'), 'changed\n');
    const trace = join(root, 'git-trace.txt');
    const env = { ...guardedGitEnv(base, realGit), CLAUDE_CONFIG_DIR: config, ANTHROPIC_API_KEY: 'sk-ant-invalid-for-test',
        GIT_TRACE: trace, DISABLE_AUTOUPDATER: '1' };
    spawnSync(claude ?? 'claude', ['-p', 'hi', '--max-turns', '1'], { cwd: repo, env, input: '', encoding: 'utf8', timeout: 120_000 });
    const commands = tracedCommands(existsSync(trace) ? readFileSync(trace, 'utf8') : '');
    process.stderr.write(`session-start git: ${[...new Set(commands)].join(' ')}\n`);
    assert.ok(commands.includes('status'), `the session ran its start-up git status (trace: ${commands.join(' ')})`);
    for (const c of kNetwork) assert.ok(!commands.includes(c), `the session ran git ${c} at its start`);
    assert.deepEqual(commands.filter((c) => ['add', 'commit', 'stash', 'checkout', 'reset', 'submodule'].includes(c)), [],
        'the session ran a git command that writes');
});

void test('the trace reader finds each git process\'s command', () => {
    const lines = [
        "12:00:00.000000 git.c:476 trace: built-in: git status --short",
        "12:00:00.000000 git.c:476 trace: built-in: git -c core.hooksPath=/dev/null --no-optional-locks log --oneline",
        "12:00:00.000000 run-command.c:667 trace: run_command: git ls-remote origin",
        "12:00:00.000000 git.c:476 trace: built-in: git 'rev-parse' --show-toplevel",
    ].join('\n');
    assert.deepEqual(tracedCommands(lines), ['status', 'log', 'ls-remote', 'rev-parse']);
});

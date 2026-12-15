// The one Claude the driver runs (claude.ts): the person's own, named by --claude, never one the driver installs. No
// Claude runs here: its version is a made-up answer.

import assert from 'node:assert/strict';
import { readFileSync } from 'node:fs';
import { join } from 'node:path';
import { test } from 'node:test';

import type { Account } from '../../src/account.js';
import { claudeFolders, findClaude, kClaudeDeadlineMs, kMeasuredClaude, olderThan, versionOf, type VersionRun } from '../../src/claude.js';
import { prepare } from '../../src/run.js';
import { programsOf } from '../../src/wall.js';

const kPackage = join(import.meta.dirname, '..', '..', '..');

void test('the measured Claude is the one the pinned SDK was built with, and the fixtures were recorded on', () => {
    const sdk = JSON.parse(readFileSync(join(kPackage, 'node_modules', '@anthropic-ai', 'claude-agent-sdk', 'package.json'),
        'utf8')) as { claudeCodeVersion?: string };
    assert.equal(sdk.claudeCodeVersion, kMeasuredClaude, 'a new SDK pin: measure the walls on its Claude, then move kMeasuredClaude');
    assert.ok(readFileSync(join(kPackage, 'test', 'agents-walk.ts'), 'utf8').includes(`(${kMeasuredClaude},`));
});

void test('the driver installs no Claude of its own: the SDK\'s per-platform packages stay optional and are left out', () => {
    const lock = JSON.parse(readFileSync(join(kPackage, 'package-lock.json'), 'utf8')) as
        { packages: Record<string, { optional?: boolean; dev?: boolean }> };
    const optional = Object.entries(lock.packages).filter(([, p]) => p.optional === true).map(([name]) => name);
    // setup installs with --omit=optional: only the bundled Claude may be optional, so nothing else is left out.
    assert.ok(optional.length > 0);
    for (const name of optional) {
        assert.match(name, /^node_modules\/@anthropic-ai\/claude-agent-sdk-(darwin|linux|win32)-[a-z0-9]+(-musl)?$/, name);
    }
});

void test('versionOf reads `claude --version`, and olderThan orders versions by number', () => {
    assert.equal(versionOf('2.1.322 (Claude Code)\n'), '2.1.322');
    assert.equal(versionOf('  10.0.1\n'), '10.0.1');
    assert.equal(versionOf('Claude Code 2.1.322'), undefined);
    assert.equal(versionOf('2.1'), undefined);
    assert.equal(versionOf('2.1.3.4'), undefined);
    assert.equal(versionOf(''), undefined);
    assert.ok(olderThan('2.1.289', '2.1.322'));
    assert.ok(olderThan('2.0.999', '2.1.0'));
    assert.ok(olderThan('1.9.9', '2.0.0'));
    assert.ok(!olderThan('2.1.322', '2.1.322'));
    assert.ok(!olderThan('2.1.1000', '2.1.322'), 'numbers, not text');
    assert.ok(!olderThan('3.0.0', '2.1.322'));
});

const account = (name: string): Account => ({ name, dir: '/h/a', configDir: '/h/c', token: 't' });

/** A start of `argv` whose Claude answers `run`, with `found` the claude on the PATH; what it ran, and the error line or the arguments. */
function start(argv: string[], run: VersionRun, found?: string): { ran: string[]; looked: boolean; result: ReturnType<typeof prepare> } {
    const ran: string[] = [];
    let looked = false;
    const result = prepare(['--account', 'main', '--cwd', '/w', ...argv], () => true, (n) => { looked = true; return account(n); },
        () => undefined, undefined, { home: '/h', platform: 'darwin', realpath: (p) => p }, (path) => { ran.push(path); return run; }, () => found);
    return { ran, looked, result };
}

function refusal(r: ReturnType<typeof prepare>): { cause: string; fix: string } {
    assert.ok('refusal' in r, JSON.stringify(r));
    assert.deepEqual(r.refusal.map((m) => m.kind), ['hello', 'error']);
    const e = r.refusal[1];
    assert.ok(e?.kind === 'error' && e.code === 'other');
    return e;
}

const printed = (v: string): VersionRun => ({ status: 0, out: `${v} (Claude Code)\n` });

void test('a start with no --claude and no claude found is refused before anything runs or is read', () => {
    const s = start([], printed(kMeasuredClaude));
    const e = refusal(s.result);
    assert.match(e.cause, /no Claude executable is named with --claude, and none is on the PATH or in ~\/\.local\/bin/);
    assert.match(e.fix, /--claude <path>/);
    assert.match(e.fix, /claude\.ai\/install\.sh/);
    assert.deepEqual(s.ran, []);
    assert.equal(s.looked, false);
});

void test('a drivers file with no --claude runs the server\'s configured claude, else the one found, under the same checks', () => {
    // The live drivers files from before setup wrote --claude: the AI still starts, on the person's own claude.
    const found = start([], printed(kMeasuredClaude), '/h/.local/bin/claude');
    assert.ok('args' in found.result && found.result.args.claudePath === '/h/.local/bin/claude');
    assert.deepEqual(found.ran, ['/h/.local/bin/claude']);
    const old = start([], printed('2.1.289'), '/h/.local/bin/claude');
    assert.match(refusal(old.result).cause, /\/h\/\.local\/bin\/claude is Claude Code 2\.1\.289, older than/);
    const verified = ['--account-email', 'p@example.com', '--verified-helper', '/s/helper', '--auth-claude', '/opt/homebrew/bin/claude'];
    const configured = start(verified, printed(kMeasuredClaude), '/h/.local/bin/claude');
    assert.ok('args' in configured.result && configured.result.args.claudePath === '/opt/homebrew/bin/claude',
        'the claude the account signs in with, never another found on the PATH');
    assert.deepEqual(configured.ran, ['/opt/homebrew/bin/claude']);
    assert.ok('args' in start(['--claude', '/u/bin/claude'], printed(kMeasuredClaude), '/h/.local/bin/claude').result);
    assert.deepEqual(start(['--claude', '/u/bin/claude'], printed(kMeasuredClaude), '/h/.local/bin/claude').ran, ['/u/bin/claude'],
        '--claude wins over a claude found');
});

void test('findClaude looks in the PATH\'s absolute folders, then where Claude Code\'s installers put it', () => {
    const at = (...paths: string[]) => (p: string) => paths.includes(p);
    assert.equal(findClaude('/a:rel:/b', '/h', at('/b/claude', '/h/.local/bin/claude')), '/b/claude');
    assert.equal(findClaude('rel', '/h', at('rel/claude', '/h/.local/bin/claude')), '/h/.local/bin/claude', 'no relative folder');
    assert.equal(findClaude(undefined, '/h', at('/h/.claude/local/claude', '/usr/local/bin/claude')), '/h/.claude/local/claude');
    assert.equal(findClaude('/usr/bin', undefined, at('/opt/homebrew/bin/claude')), '/opt/homebrew/bin/claude');
    assert.equal(findClaude('/a', '/h', at()), undefined);
    const looked: string[] = [];
    findClaude('/a:/usr/bin:/a', '/h', (p) => { looked.push(p); return false; });
    assert.deepEqual(looked, ['/a/claude', '/usr/bin/claude', '/h/.local/bin/claude', '/h/.claude/local/claude',
        '/opt/homebrew/bin/claude', '/usr/local/bin/claude'], 'each folder once');
    assert.deepEqual(claudeFolders('~'), ['/opt/homebrew/bin', '/usr/local/bin', '/usr/bin'], 'no HOME that is not absolute');
});

void test('a start runs the --claude it names, asks its version, and refuses one older than measured or that does not run', () => {
    const ok = start(['--claude', '/u/bin/claude'], printed(kMeasuredClaude));
    assert.ok('args' in ok.result && ok.result.args.claudePath === '/u/bin/claude');
    assert.deepEqual(ok.ran, ['/u/bin/claude']);
    assert.ok('args' in start(['--claude', '/u/bin/claude'], printed('2.2.0')).result, 'newer starts');
    const old = start(['--claude', '/u/bin/claude'], printed('2.1.289'));
    assert.match(refusal(old.result).cause, /is Claude Code 2\.1\.289, older than 2\.1\.322/);
    assert.equal(old.looked, false);
    assert.match(refusal(start(['--claude', '/u/bin/claude'], { error: 'ENOENT' }).result).cause,
        /could not be started \(No such file or directory\)/);
    // A --version past its deadline is a slow machine: the version unknown, the start goes on (Glenn, 2026-12-12: "We
    // shouldn't be red because we are overloaded. We should just be slower."). The deadline is 60 s.
    const slow = start(['--claude', '/u/bin/claude'], 'timeout');
    assert.ok('args' in slow.result && slow.result.args.claudePath === '/u/bin/claude', 'a slow --version starts');
    assert.equal(kClaudeDeadlineMs, 60_000);
    assert.match(refusal(start(['--claude', '/u/bin/claude'], { status: 1, out: '' }).result).cause, /exited with status 1/);
    assert.match(refusal(start(['--claude', '/u/bin/claude'], { signal: 9 }).result).cause, /signal 9/);
    assert.match(refusal(start(['--claude', 'claude'], printed(kMeasuredClaude)).result).cause, /not an absolute path/);
});

void test('a verified account signs in with the same Claude the AI runs, or the start is refused', () => {
    const verified = (auth: string) => ['--claude', '/u/bin/claude', '--account-email', 'p@example.com', '--verified-helper',
        '/s/helper', '--auth-claude', auth];
    assert.ok('args' in start(verified('/u/bin/claude'), printed(kMeasuredClaude)).result);
    const two = start(verified('/opt/homebrew/bin/claude'), printed(kMeasuredClaude));
    assert.match(refusal(two.result).cause, /two Claude executables are configured/);
    assert.deepEqual(two.ran, []);
});

void test('the person\'s Claude, its real file and the folder it is in are programs no tool may write, never HOME or above', () => {
    const links: Record<string, string> = { '/h/.local/bin/claude': '/h/.local/share/claude/versions/2.1.322', '/h/claude': '/h/claude',
        '/opt/homebrew/bin/claude': '/opt/homebrew/lib/node_modules/@anthropic-ai/claude-code/cli.js' };
    const real = (p: string): string => links[p] ?? p;
    const of = (claude: string): string[] => programsOf('/h', '/usr/bin/node', '/h/.nexus/server/current/drivers/claude', {}, claude, real);
    assert.deepEqual(of('/h/.local/bin/claude'), ['/usr/bin', '/h/.nexus/server/current/drivers/claude', '/h/.local/bin/claude',
        '/h/.local/share/claude/versions/2.1.322', '/h/.local/share/claude/versions']);
    assert.deepEqual(of('/h/claude'), ['/usr/bin', '/h/.nexus/server/current/drivers/claude', '/h/claude']);
    assert.deepEqual(of('/opt/homebrew/bin/claude'), ['/usr/bin', '/h/.nexus/server/current/drivers/claude', '/opt/homebrew/bin/claude',
        '/opt/homebrew/lib/node_modules/@anthropic-ai/claude-code/cli.js', '/opt/homebrew/lib/node_modules/@anthropic-ai/claude-code']);
});

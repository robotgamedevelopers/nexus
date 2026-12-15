// The driver's --check (check.ts; docs/driver-protocol.md, "Checking that a driver can start") on a made-up machine:
// no real directory is listed, no file is read or made, and no process runs.

import assert from 'node:assert/strict';
import { test } from 'node:test';

import type { Account, AccountRefusal } from '../../src/account.js';
import { checkStart, kCheckDeadlineMs, kSettingsUnread, oauthSettingsArgs, realCheckSystem, type CheckSystem, type VersionRun } from '../../src/check.js';
import { runForCheck } from '../../src/claude.js';
import { kMeasuredClaude } from '../../src/claude.js';
import { listedTools, toolProblems, type Listed } from '../../src/tool-check.js';
import { parseArguments } from '../../src/driver.js';
import type { DriverMessage } from '../../src/protocol.js';

const kHome = '/Users/person';
const kClaude = '/Users/person/.local/bin/claude';

function failure(code: string): Error {
    return Object.assign(new Error(`${code}: refused`), { code });
}

/** What `claude --version` prints. */
const printed = (version: string): VersionRun => ({ status: 0, out: `${version} (Claude Code)\n` });

/** A machine whose every answer can be changed; it records what ran and with what deadline. */
function machine(change: Partial<CheckSystem> = {}): CheckSystem & { runs: [string, number][]; helperRuns: [string, string[], number][] } {
    const runs: [string, number][] = [];
    const helperRuns: [string, string[], number][] = [];
    const sys: CheckSystem = {
        platform: 'darwin',
        arch: 'arm64',
        home: kHome,
        realpath: (path) => path,
        listDir: () => undefined,
        exists: () => false,
        executable: () => undefined,
        readGrant: () => ({ mode: 0o600, text: JSON.stringify({ version: 1, email: 'person@example.com', credential: {} }) }),
        runVersion: (path, deadlineMs): Promise<VersionRun> => {
            runs.push([path, deadlineMs]);
            return Promise.resolve(printed(kMeasuredClaude));
        },
        runHelper: (helper, args, deadlineMs): Promise<VersionRun> => {
            helperRuns.push([helper, [...args], deadlineMs]);
            return Promise.resolve({ status: 0, out: '' });
        },
        tools: () => Promise.resolve([]),
        ...change,
    };
    return Object.assign(sys, { runs, helperRuns });
}

const account: Account = { name: 'main', dir: `${kHome}/.nexus/server/accounts/main`,
    configDir: `${kHome}/.nexus/server/harness/claude/main`, token: 'unused' };
const signedIn = (): Account => ({ ...account });
const signedOut = (): AccountRefusal => ({ cause: 'the account main is not logged in', fix: 'sign in to main' });

type ErrorLine = Extract<DriverMessage, { kind: 'error' }>;

/** A check of `argv`, with --claude kClaude unless `claude` is false (or argv names one). */
async function check(argv: string[], sys = machine(), find: (name: string, verified: boolean) => Account | AccountRefusal = signedIn,
    tools?: { cause: string; fix: string }, claude = true): Promise<{ hello: DriverMessage; last: DriverMessage }> {
    const named = claude && !argv.includes('--claude') ? ['--claude', kClaude] : [];
    const lines = await checkStart(['--account', 'main', '--cwd', '/work', ...named, ...argv, '--check'], sys, find, tools);
    assert.equal(lines.length, 2);
    const [hello, last] = lines;
    assert.ok(hello?.kind === 'hello' && hello.features?.includes('check') === true);
    assert.ok(last !== undefined);
    return { hello, last };
}

async function failed(argv: string[], step: string, sys = machine(), find = signedIn as (name: string, verified: boolean) => Account | AccountRefusal,
    tools?: { cause: string; fix: string }, claude = true): Promise<ErrorLine> {
    const { last } = await check(argv, sys, find, tools, claude);
    assert.ok(last.kind === 'error', JSON.stringify(last));
    assert.equal(last.check, step, JSON.stringify(last));
    assert.ok(last.cause !== '' && last.fix !== '');
    return last;
}

void test('parseArguments takes --check, a flag with no value', () => {
    assert.deepEqual(parseArguments(['--account', 'a', '--cwd', '/w', '--check']),
        { account: 'a', cwd: '/w', settingSources: [], check: true });
    assert.deepEqual(parseArguments(['--check', '--account', 'a', '--cwd', '/w', '--limit', 'cwd']),
        { account: 'a', cwd: '/w', settingSources: [], limit: 'cwd', check: true });
    assert.equal('check' in parseArguments(['--account', 'a', '--cwd', '/w']), false);
});

void test('a good start is ready, and the Claude --claude names is run with --version, under the deadline', async () => {
    const sys = machine();
    const { hello, last } = await check([], sys);
    assert.deepEqual(hello, { kind: 'hello', protocol: 1, harness: 'claude', features: ['limit', 'native-bus', 'steer', 'settled', 'check'] });
    assert.deepEqual(last, { kind: 'ready' });
    assert.deepEqual(sys.runs, [[kClaude, kCheckDeadlineMs]]);
    // 60 s a step (Glenn, 2026-12-12: "like 30s or 60s"): slower under load, never failed for it.
    assert.equal(kCheckDeadlineMs, 60_000);
});

void test('with no --claude the check fails the harness and runs nothing: there is no Claude of the driver\'s own', async () => {
    const sys = machine({ exists: () => true });
    const none = await failed([], 'harness', sys, signedIn, undefined, false);
    assert.match(none.cause, /no Claude executable is named/);
    assert.match(none.fix, /--claude <path>/);
    assert.deepEqual(sys.runs, []);
    const relative = await failed(['--claude', 'claude'], 'harness', sys);
    assert.equal(relative.path, 'claude');
    assert.deepEqual(sys.runs, []);
});

void test('with no --claude the check runs the claude found, as a start does (a drivers file from before setup named it)', async () => {
    const sys = machine({ findClaude: () => kClaude });
    const { last } = await check([], sys, signedIn, undefined, false);
    assert.deepEqual(last, { kind: 'ready' });
    assert.deepEqual(sys.runs, [[kClaude, kCheckDeadlineMs]]);
    const old = machine({ findClaude: () => kClaude, runVersion: () => Promise.resolve({ status: 0, out: '2.1.289 (Claude Code)\n' }) });
    assert.match((await failed([], 'harness', old, signedIn, undefined, false)).cause, /older than/);
});

void test('the Claude\'s version: the measured one or newer is ready, an older one or none is refused, naming the version', async () => {
    const running = (run: VersionRun) => machine({ runVersion: () => Promise.resolve(run) });
    assert.deepEqual((await check([], running(printed('2.1.400')))).last, { kind: 'ready' });
    assert.deepEqual((await check([], running(printed('3.0.0')))).last, { kind: 'ready' });
    const old = await failed([], 'harness', running(printed('2.1.289')));
    assert.match(old.cause, /Claude Code 2\.1\.289, older than 2\.1\.322/);
    assert.match(old.fix, /update/);
    assert.equal(old.path, kClaude);
    const unknown = await failed([], 'harness', running({ status: 0, out: 'something else\n' }));
    assert.match(unknown.cause, /printed no version/);
});

void test('a verified account\'s --auth-claude must be the same Claude as --claude', async () => {
    const verified = (auth: string) => ['--account-email', 'person@example.com', '--verified-helper', '/opt/helper', '--auth-claude', auth];
    const find = (): Account => ({ ...account, token: '' });
    assert.deepEqual((await check(verified(kClaude), machine(), find)).last, { kind: 'ready' });
    const two = await failed(verified('/opt/other/claude'), 'harness', machine(), find);
    assert.match(two.cause, /two Claude executables are configured/);
});

void test('the limit is checked as a start checks it, on the person\'s Claude', async () => {
    assert.deepEqual((await check(['--limit', 'cwd'])).last, { kind: 'ready' });
    const elsewhere = await failed(['--limit', 'cwd'], 'limit', machine({ platform: 'freebsd' }));
    assert.match(elsewhere.cause, /cannot limit it on freebsd/);
    await failed(['--limit', 'cwd', '--cwd', kHome], 'limit');
    const unresolved = machine({ realpath: () => { throw failure('ENOENT'); } });
    await failed(['--limit', 'cwd'], 'limit', unresolved);
});
void test('a sandbox that cannot be set up fails the limit for a limited AI, the harness otherwise', async () => {
    const setup = { cause: 'NEXUS_SANDBOX_BIN is not set', fix: 'start the driver from nexus-server' };
    const limited = await failed(['--limit', 'cwd'], 'limit', machine(), signedIn, setup);
    assert.match(limited.cause, /NEXUS_SANDBOX_BIN is not set/);
    assert.equal(limited.fix, setup.fix);
    await failed([], 'harness', machine(), signedIn, setup);
});

void test('a cwd that cannot be listed names the path and the errno', async () => {
    const refusing = (code: string) => machine({ listDir: (path) => { if (path === '/work') throw failure(code); } });
    const privacy = await failed([], 'cwd', refusing('EPERM'));
    assert.equal(privacy.path, '/work');
    assert.equal(privacy.errno, 'EPERM');
    assert.match(privacy.cause, /^macOS privacy refused listing the working directory \/work \(Operation not permitted\)/);
    const linux = await failed([], 'cwd', { ...refusing('EPERM'), platform: 'linux', arch: 'x64',
        exists: () => true });
    assert.doesNotMatch(linux.cause, /macOS/);
    const locked = await failed([], 'cwd', refusing('EACCES'));
    assert.equal(locked.errno, 'EACCES');
    assert.match(locked.cause, /\/work/);
    const absent = await failed([], 'cwd', refusing('ENOENT'));
    assert.equal(absent.errno, 'ENOENT');
});

void test('a missing login is no-credential, naming the account', async () => {
    const e = await failed([], 'account', machine(), signedOut);
    assert.equal(e.code, 'no-credential');
    assert.equal(e.account, 'main');
    assert.equal(e.cause, 'the account main is not logged in');
});

void test('a verified account needs its grant for the configured email and its broker', async () => {
    const verified = ['--account-email', 'Person@Example.com', '--verified-helper', '/opt/helper', '--auth-claude', kClaude];
    const asked: boolean[] = [];
    const find = (_name: string, isVerified: boolean): Account => { asked.push(isVerified); return { ...account, token: '' }; };
    assert.deepEqual((await check(verified, machine(), find)).last, { kind: 'ready' });
    assert.deepEqual(asked, [true]);
    const missing = await failed(verified, 'account', machine({ readGrant: () => { throw failure('ENOENT'); } }), find);
    assert.equal(missing.code, 'no-credential');
    assert.equal(missing.account, 'main');
    const other = machine({ readGrant: () => ({ mode: 0o600, text: JSON.stringify({ version: 1, email: 'other@example.com' }) }) });
    assert.equal((await failed(verified, 'account', other, find)).code, 'no-credential');
    const open = await failed(verified, 'account', machine({ readGrant: () => ({ mode: 0o644, text: '{}' }) }), find);
    assert.equal(open.code, 'other');
    const noBroker = machine({ executable: (path) => { if (path === '/opt/helper') throw failure('ENOENT'); } });
    const broker = await failed(verified, 'account', noBroker, find);
    assert.equal(broker.code, 'other');
    assert.equal(broker.path, '/opt/helper');
    assert.equal(broker.errno, 'ENOENT');
});

void test('a verified account\'s Claude must be one whose OAuth settings the renewal can read', async () => {
    // Claude Code 2.1.339 (2026-12-07): the helper could not read its OAuth settings, every renewal was refused, and
    // the harness updater kept it because this check never read them. A harness update's check before and after an
    // install is this check (docs/harness-updates.md), so a Claude nexus cannot renew on is sent back.
    const verified = ['--account-email', 'person@example.com', '--verified-helper', '/opt/helper', '--auth-claude', kClaude];
    const find = (): Account => ({ ...account, token: '' });
    const good = machine();
    assert.deepEqual((await check(verified, good, find)).last, { kind: 'ready' });
    assert.deepEqual(good.helperRuns, [['/opt/helper', ['settings', '--claude', kClaude], kCheckDeadlineMs]]);
    assert.deepEqual(oauthSettingsArgs(kClaude), ['settings', '--claude', kClaude]);
    // A legacy account is renewed by no helper here: nothing is run.
    const legacy = machine();
    assert.deepEqual((await check([], legacy)).last, { kind: 'ready' });
    assert.deepEqual(legacy.helperRuns, []);
    const helping = (run: VersionRun) => machine({ runHelper: () => Promise.resolve(run) });
    const unread = await failed(verified, 'harness', helping({ status: kSettingsUnread, out: '' }), find);
    assert.match(unread.cause, /OAuth settings could not be read, so nexus could not renew main's login on it/);
    assert.match(unread.fix, /nexus-server harnesses/);
    assert.equal(unread.path, kClaude);
    assert.equal(unread.status, 17);
    assert.equal(unread.code, 'other');
    const slow = await failed(verified, 'harness', helping('timeout'), find);
    assert.equal(slow.errno, 'ETIMEDOUT');
    assert.equal(slow.path, '/opt/helper');
    assert.equal((await failed(verified, 'harness', helping({ error: 'EACCES' }), find)).errno, 'EACCES');
    assert.equal((await failed(verified, 'harness', helping({ signal: 9 }), find)).signal, 9);
    assert.equal((await failed(verified, 'harness', helping({ status: 13, out: '' }), find)).status, 13);
});

void test('a named Claude that dies, fails, hangs or cannot start fails the harness', async () => {
    const running = (run: VersionRun) => machine({ runVersion: () => Promise.resolve(run) });
    const claude = ['--claude', '/opt/claude'];
    assert.equal((await failed(claude, 'harness', running({ signal: 15 }))).signal, 15);
    assert.equal((await failed(claude, 'harness', running({ status: 2, out: '' }))).status, 2);
    const slow = await failed(claude, 'harness', running('timeout'));
    assert.equal(slow.errno, 'ETIMEDOUT');
    assert.equal(slow.path, '/opt/claude');
    const absent = await failed(claude, 'harness', running({ error: 'ENOENT' }));
    assert.equal(absent.errno, 'ENOENT');
    assert.equal(absent.path, '/opt/claude');
});

void test('bad arguments and a bad startup context name their step', async () => {
    await failed(['--unknown', 'x'], 'arguments');
    await failed(['--startup-context-fd', '987'], 'definition');
});

void test('a tool a harness refuses fails the tools step, naming it; the real listing passes', async () => {
    // nexus_sprint's action pattern as it shipped on 2026-11-30: Antigravity refused the toolbox, and every session of
    // the AI ended before a turn. An install's canary runs this check from the new build (docs/builds.md "The canary").
    const lookahead = '^(?!(?:run|worker|dash)(?: |$))[a-z][a-z-]{0,31}( [a-z][a-z-]{0,31}){0,2}$';
    const planted = (): Promise<Listed> => Promise.resolve([
        { name: 'nexus_bus_send', inputSchema: { type: 'object', properties: { to: { type: 'string' } } } },
        { name: 'nexus_sprint', inputSchema: { type: 'object', properties: { action: { type: 'string', pattern: lookahead } } } },
    ]);
    const line = await failed([], 'tools', machine({ tools: planted }));
    assert.match(line.cause, /nexus_sprint/);
    assert.doesNotMatch(line.cause, /nexus_bus_send/);
    const notObject = await failed([], 'tools', machine({
        tools: () => Promise.resolve([{ name: 'x', inputSchema: { type: 'string' } }]) }));
    assert.match(notObject.cause, /x: its arguments are not an object/);
    const real = await listedTools();
    assert.ok(real.some((t) => t.name === 'nexus_sprint'), 'the real listing has nexus_sprint');
    assert.deepEqual(toolProblems(real), []);
    assert.equal(realCheckSystem(kHome).tools, listedTools);
    assert.equal(realCheckSystem(kHome).runHelper, runForCheck);
});

// An AI's memory (src/memory.ts, docs/accounts.md "Where an AI's memory lives"): one directory that belongs to the AI,
// the same on every account it runs on, made for a fresh AI, named by ais.json's "memory" for an AI that already has
// one, and the one directory around which the wall opens. No process, no socket, no network, no time; files only
// inside the test's working directory.

import assert from 'node:assert/strict';
import { existsSync, mkdirSync, mkdtempSync, readdirSync, readFileSync, realpathSync, rmSync, statSync, symlinkSync, writeFileSync } from 'node:fs';
import { dirname, join } from 'node:path';
import { after, test } from 'node:test';

import { configDirOf, type Account } from '../../src/account.js';
import { checkStart, type CheckSystem } from '../../src/check.js';
import { parseArguments } from '../../src/driver.js';
import {
    adoptAccountMemory, defaultMemoryDir, isDefaultMemoryDir, kAIsUnderHome, memoryDirRefusal, openMemoryDir, withMemory,
    type AdoptFs,
} from '../../src/memory.js';
import { prepare } from '../../src/run.js';
import { carveOut, outsideOf, wallOptions, type WallOptions } from '../../src/wall.js';

const scratch = realpathSync(mkdtempSync(join(process.cwd(), '.memory-unit-')));
after(() => { rmSync(scratch, { recursive: true, force: true }); });

const kPath = { PATH: '/usr/bin:/bin' };

/** A HOME of its own, with ~/.nexus/server made as the server makes it, and a working directory beside it. */
function machine(): { home: string; cwd: string } {
    const home = mkdtempSync(join(scratch, 'home-'));
    mkdirSync(join(home, '.nexus/server/accounts'), { recursive: true, mode: 0o700 });
    const cwd = mkdtempSync(join(scratch, 'work-'));
    return { home, cwd };
}

function accountOf(home: string, name: string): Account {
    return { name, dir: `${home}/.nexus/server/accounts/${name}`, configDir: configDirOf(home, name), token: 'not-a-token' };
}

/** The driver's start on `account`, as the server starts it: arguments read, the memory opened, the wall built. */
function start(home: string, cwd: string, account: string, memory: string, limited: boolean,
    env: Record<string, string> = kPath): { options: WallOptions; memoryDir: string } {
    const argv = ['--account', account, '--cwd', cwd, ...(limited ? ['--limit', 'cwd'] : []), '--memory-dir', memory];
    const ready = prepare(argv, (p) => existsSync(p), (name) => accountOf(home, name), () => undefined, undefined,
        { home, platform: process.platform, realpath: (p) => realpathSync(p) });
    assert.ok(!('refusal' in ready), JSON.stringify(ready));
    const memoryDir = ready.args.memoryDir;
    assert.ok(memoryDir !== undefined, 'the driver took the AI\'s memory directory');
    const options = wallOptions(ready.account, home, ready.args.cwd, () => undefined, 1, env, { hook: true }, limited,
        [], [], [], memoryDir);
    return { options, memoryDir };
}

async function decision(o: WallOptions, tool: string, cwd: string, file: string): Promise<string | undefined> {
    const hook = o.hooks.PreToolUse?.[0]?.hooks[0];
    assert.ok(hook !== undefined);
    const out = await hook({ hook_event_name: 'PreToolUse', tool_name: tool, cwd,
        tool_input: { file_path: file, content: 'x' } } as never, undefined, { signal: new AbortController().signal });
    return (out as { hookSpecificOutput?: { permissionDecision?: string } }).hookSpecificOutput?.permissionDecision;
}

function autoMemory(o: WallOptions, dir: string): unknown {
    const s = withMemory(o.settings, dir);
    return typeof s === 'object' ? s.autoMemoryDirectory : undefined;
}

// The gap this closes (2026-12-01): an AI woke on another account to an empty memory, because Claude kept it under the
// account's own state (harness/claude/<account>/projects/<directory>/memory). Now the memory is the AI's: what it
// wrote on one account is what it reads on the next, from the one directory, limited or not.
void test('memory written on one account is there after switching to another', async () => {
    for (const limited of [true, false]) {
        const { home, cwd } = machine();
        const memory = defaultMemoryDir(home, 'rowan');
        const onA = start(home, cwd, 'a', memory, limited);
        const onB = start(home, cwd, 'b', memory, limited);
        assert.notEqual(configDirOf(home, 'a'), configDirOf(home, 'b'), 'two accounts, two Claude state directories');
        assert.equal(onA.memoryDir, onB.memoryDir, `limited ${String(limited)}: one memory directory on both accounts`);
        assert.equal(autoMemory(onA.options, onA.memoryDir), realpathSync(memory));
        assert.equal(autoMemory(onB.options, onB.memoryDir), realpathSync(memory));
        const note = join(onA.memoryDir, 'MEMORY.md');
        assert.equal(await decision(onA.options, 'Write', cwd, note), undefined, `limited ${String(limited)}: written on a`);
        writeFileSync(note, '- the index\n');
        assert.equal(await decision(onB.options, 'Read', cwd, note), undefined, `limited ${String(limited)}: read on b`);
        assert.equal(await decision(onB.options, 'Edit', cwd, note), undefined, `limited ${String(limited)}: kept on b`);
        assert.equal(readFileSync(join(onB.memoryDir, 'MEMORY.md'), 'utf8'), '- the index\n');
    }
});

void test('a fresh AI gets an empty memory directory that exists, made only by a start', () => {
    const { home } = machine();
    const dir = defaultMemoryDir(home, 'fresh');
    assert.ok(isDefaultMemoryDir(dir, home));
    // A check makes nothing.
    assert.deepEqual(openMemoryDir(dir, home, false), { dir });
    assert.equal(existsSync(dir), false);
    const opened = openMemoryDir(dir, home);
    assert.deepEqual(opened, { dir: realpathSync(dir) });
    assert.ok(statSync(dir).isDirectory());
    assert.deepEqual(readdirSync(dir), []);
    if (process.platform !== 'win32') assert.equal(statSync(dir).mode & 0o777, 0o700);
    // Opened again, it is the same directory, as it was.
    writeFileSync(join(dir, 'MEMORY.md'), 'kept\n');
    assert.deepEqual(openMemoryDir(dir, home), opened);
    assert.equal(readFileSync(join(dir, 'MEMORY.md'), 'utf8'), 'kept\n');
});

// ais.json's "memory": an AI that kept its memory somewhere before nexus is pointed at it, and uses it as it is.
void test('ais.json\'s memory names a directory the AI already has, which must be there', async () => {
    const { home, cwd } = machine();
    const own = join(scratch, 'kept', 'memory');
    mkdirSync(own, { recursive: true });
    writeFileSync(join(own, 'MEMORY.md'), 'mine\n');
    for (const limited of [true, false]) {
        const s = start(home, cwd, 'a', own, limited);
        assert.equal(s.memoryDir, own);
        assert.equal(autoMemory(s.options, s.memoryDir), own);
        assert.equal(await decision(s.options, 'Write', cwd, join(own, 'new.md')), undefined, `limited ${String(limited)}`);
        assert.equal(await decision(s.options, 'Read', cwd, join(own, 'MEMORY.md')), undefined, `limited ${String(limited)}`);
    }
    // Named but not there: refused, never made empty in its place (a mistyped name).
    const missing = join(scratch, 'kept', 'mistyped');
    const r = openMemoryDir(missing, home);
    assert.ok('cause' in r && r.cause.includes('does not exist') && r.fix.includes('"memory"'));
    assert.equal(existsSync(missing), false);
    const refused = prepare(['--account', 'a', '--cwd', cwd, '--memory-dir', missing], (p) => existsSync(p),
        (name) => accountOf(home, name), () => undefined, undefined, { home, platform: process.platform, realpath: realpathSync });
    assert.ok('refusal' in refused && JSON.stringify(refused.refusal).includes('does not exist'));
    // Not a directory.
    writeFileSync(join(scratch, 'kept', 'file'), 'x');
    assert.ok('cause' in openMemoryDir(join(scratch, 'kept', 'file'), home));
});

void test('a memory directory is never the home, ~/.ssh, a login or the rest of ~/.nexus, however it is reached', () => {
    const { home } = machine();
    const h = '/Users/me';
    assert.equal(memoryDirRefusal('/Users/me/memory', h), undefined);
    assert.equal(memoryDirRefusal('/Volumes/nova/ai/rowan/memory', h), undefined);
    assert.equal(memoryDirRefusal(`${h}/${kAIsUnderHome}/rowan/memory`, h), undefined);
    for (const bad of ['/', '/Users', h, `${h}/.ssh`, `${h}/.ssh/m`, `${h}/.nexus/server/accounts/a/memory`,
        `${h}/.nexus`, `${h}/.nexus/server/harness/claude/a/projects/x/memory`, `${h}/${kAIsUnderHome}/rowan`,
        `${h}/${kAIsUnderHome}/rowan/memory/deeper`, `${h}/${kAIsUnderHome}/.bad/memory`]) {
        assert.ok(memoryDirRefusal(bad, h) !== undefined, bad);
    }
    // A link that leads into the logins is judged where it leads.
    const accounts = join(home, '.nexus/server/accounts/a');
    mkdirSync(accounts, { recursive: true });
    const link = join(scratch, 'link-to-a-login');
    symlinkSync(accounts, link);
    const r = openMemoryDir(link, home);
    assert.ok('cause' in r && r.cause.includes('logins'), JSON.stringify(r));
    // The wall refuses one that is, holds or is inside what no AI writes, whatever the driver said before it.
    const cwd = mkdtempSync(join(scratch, 'work-'));
    const a = accountOf(home, 'a');
    for (const bad of [join(home, '.claude'), join(home, '.nexus/server/accounts/a')]) {
        mkdirSync(bad, { recursive: true });
        assert.throws(() => wallOptions(a, home, cwd, () => undefined, 1, kPath, { hook: true }, true, [], [], [], bad),
            /memory directory/, bad);
    }
});

// The wall opens the one directory: not the AI's other state beside it, not another AI's memory, not the server's
// files, not the account's Claude settings; and nothing above the memory is granted to write.
void test('the wall lets the AI write its memory directory and nothing beside it or above it', async () => {
    const { home, cwd } = machine();
    const memory = defaultMemoryDir(home, 'rowan');
    const other = defaultMemoryDir(home, 'other');
    mkdirSync(other, { recursive: true });
    mkdirSync(join(home, '.nexus/server/harness/claude/a'), { recursive: true });
    writeFileSync(join(home, '.nexus/server/ais/rowan-notes'), 'x');
    mkdirSync(join(dirname(memory), 'beside'), { recursive: true });
    const walls: [string, Record<string, string>, boolean][] = [
        ['limited', kPath, true],
        ['held to the process wall', { ...kPath, NEXUS_WALL_READ: '', NEXUS_WALL_WRITE: '' }, false],
        ['unlimited', kPath, false],
    ];
    for (const [what, env, limited] of walls) {
        const s = start(home, cwd, 'a', memory, limited, env);
        assert.equal(await decision(s.options, 'Write', cwd, join(s.memoryDir, 'note.md')), undefined, `${what}: its memory`);
        const walled = limited || what.startsWith('held');
        for (const file of [join(other, 'note.md'), join(dirname(s.memoryDir), 'beside', 'x.md'),
            join(home, '.nexus/server/ais/rowan-notes'), join(home, '.nexus/server/services.json'),
            join(home, '.nexus/server/harness/claude/a/settings.json'), join(home, '.nexus/server/accounts/a/oauth-token'),
            // A name not made yet beside it: a walled AI writes only its own directories. (One that is not walled
            // writes all of HOME but what is named, as before: docs/secrets.md.)
            ...(walled ? [join(dirname(s.memoryDir), 'x.md'), join(home, '.nexus/server/ais/new/memory/x.md')] : [])]) {
            assert.equal(await decision(s.options, 'Write', cwd, file), 'deny', `${what}: ${file}`);
        }
        const fsys = s.options.sandbox.filesystem;
        const above = (p: string) => p !== s.memoryDir && s.memoryDir.startsWith(`${p}/`);
        // No deny names the memory or anything above it: it would take the memory back.
        assert.ok(!(fsys?.denyWrite ?? []).some((p) => p === s.memoryDir || above(p)), `${what}: denyWrite`);
        assert.ok(!JSON.stringify(s.options.settings).includes(`Edit(/${s.memoryDir}`), `${what}: deny rules`);
        for (const p of [`${home}/.nexus`, `${home}/.nexus/server`, `${home}/.nexus/server/ais`]) {
            assert.ok(!JSON.stringify(s.options.settings).includes(`Edit(/${p}/**)`), `${what}: no deny on ${p} whole`);
        }
        // What is beside it is denied by name.
        assert.ok((fsys?.denyWrite ?? []).includes(dirname(other)), `${what}: another AI's state`);
        if (walled) {
            assert.ok((fsys?.denyWrite ?? []).includes(join(home, '.nexus/server/harness')), `${what}: the harness state`);
            // A walled AI writes its memory and its own directories; nothing that holds the memory.
            assert.ok(fsys?.allowWrite?.includes(s.memoryDir), `${what}: allowWrite`);
            assert.ok(!(fsys?.allowWrite ?? []).some(above), `${what}: nothing above the memory is written`);
            assert.ok(fsys?.allowRead?.includes(s.memoryDir), `${what}: allowRead`);
            assert.ok((s.options as { additionalDirectories?: string[] }).additionalDirectories?.includes(s.memoryDir), `${what}: Claude's own limit`);
        }
    }
});

void test('outsideOf and carveOut name everything around the one directory', () => {
    const tree: Record<string, string[]> = {
        '/h/.nexus': ['server', 'client'],
        '/h/.nexus/server': ['ais', 'store', 'harness'],
        '/h/.nexus/server/ais': ['rowan', 'emma'],
        '/h/.nexus/server/ais/rowan': ['memory', 'other'],
    };
    const list = (d: string) => tree[d] ?? [];
    assert.deepEqual(outsideOf('/h/x', '/h/y', list), ['/h/x']);
    const mem = '/h/.nexus/server/ais/rowan/memory';
    const out = outsideOf('/h/.nexus', mem, list);
    assert.deepEqual(out.sort(), ['/h/.nexus/client', '/h/.nexus/server/ais/emma', '/h/.nexus/server/ais/rowan/other',
        '/h/.nexus/server/harness', '/h/.nexus/server/store'].sort());
    // Paths that do not hold the memory stay; one that does is opened around it, and the server's names are kept.
    const carved = carveOut(['/h/.ssh', '/h/.nexus'], [mem], '/h', list);
    assert.ok(carved.includes('/h/.ssh') && carved.includes('/h/.nexus/server/ais/emma'));
    assert.ok(carved.includes('/h/.nexus/server/services.json'), 'a name the server makes later is still denied');
    assert.ok(!carved.some((p) => mem === p || mem.startsWith(`${p}/`)));
    assert.deepEqual(carveOut(['/h/.ssh'], [mem], '/h', list), ['/h/.ssh']);
});

void test('--memory-dir is one absolute directory, from the server', () => {
    assert.deepEqual(parseArguments(['--account', 'a', '--cwd', '/w', '--memory-dir', '/m']),
        { account: 'a', cwd: '/w', settingSources: [], memoryDir: '/m' });
    for (const bad of [['--memory-dir', 'rel'], ['--memory-dir', '/'], ['--memory-dir', '/m*'],
        ['--memory-dir', '/m', '--memory-dir', '/n']]) {
        const r = parseArguments(['--account', 'a', '--cwd', '/w', ...bad]);
        assert.ok('error' in r && r.error.includes('--memory-dir'), JSON.stringify(bad));
    }
    // With --no-sandbox (the admin) too: the memory is the AI's whatever its sandbox.
    const admin = parseArguments(['--account', 'a', '--cwd', '/w', '--no-sandbox', '--memory-dir', '/m']);
    assert.ok(!('error' in admin) && admin.memoryDir === '/m');
    assert.deepEqual(withMemory(undefined, '/m'), { autoMemoryDirectory: '/m' });
    assert.equal(withMemory(undefined, undefined), undefined);
});

void test('the check refuses a named memory directory that is not there, and makes nothing', async () => {
    const sys: CheckSystem = {
        platform: 'darwin', arch: 'arm64', musl: false, home: '/Users/person', nodeModules: '/n',
        realpath: (p) => p, listDir: () => undefined,
        exists: (p) => p === '/n/@anthropic-ai/claude-agent-sdk-darwin-arm64/claude' || p === '/kept/memory',
        executable: () => undefined, readGrant: () => ({ mode: 0o600, text: '' }),
        runVersion: () => Promise.resolve({ status: 0 }), tools: () => Promise.resolve([]),
    };
    const find = (): Account => accountOf('/Users/person', 'main');
    const run = (memory: string) => checkStart(['--account', 'main', '--cwd', '/work', '--memory-dir', memory, '--check'],
        sys, find);
    assert.deepEqual((await run('/kept/memory'))[1], { kind: 'ready' });
    assert.deepEqual((await run(defaultMemoryDir('/Users/person', 'fresh')))[1], { kind: 'ready' });
    const missing = (await run('/kept/gone'))[1];
    assert.ok(missing?.kind === 'error' && missing.check === 'definition' && missing.cause.includes('does not exist'));
});

void test('nexus\'s own place for an AI\'s memory is the server\'s: src/server/home.h', () => {
    const header = readFileSync(join(import.meta.dirname, '..', '..', '..', '..', '..', 'src', 'server', 'home.h'), 'utf8');
    assert.ok(header.includes(`kAIsUnderHome = "${kAIsUnderHome}";`), 'home.h names another place');
    assert.equal(defaultMemoryDir('/h/', 'rowan'), `/h/${kAIsUnderHome}/rowan/memory`);
});

/** The memory Claude kept for `account` in `cwd` before nexus gave the AI one of its own (Claude's default place). */
function keptOnAccount(home: string, account: string, cwd: string, files: Record<string, string>): string {
    const dir = join(configDirOf(home, account), 'projects', cwd.replace(/[^a-zA-Z0-9]/g, '-'), 'memory');
    mkdirSync(dir, { recursive: true });
    for (const [name, text] of Object.entries(files)) writeFileSync(join(dir, name), text);
    return dir;
}

// The gap this closes (2026-12-01, nexus 0.2.17): the first start after the AI's memory moved to nexus's own place for
// it made that place empty, and the AI woke without its memory ("Instructions no longer present: .../MEMORY.md") while
// the index it had kept on its account was still on disk. Now the start carries it in, once, while the place is empty.
void test('an AI wakes with the memory it kept on its account before nexus gave it one of its own', () => {
    for (const madeEmptyAlready of [false, true]) {
        const { home, cwd } = machine();
        const old = keptOnAccount(home, 'personal', cwd, { 'MEMORY.md': '- [a note](note.md)\n', 'note.md': 'kept\n' });
        const memory = defaultMemoryDir(home, 'rowan');
        if (madeEmptyAlready) mkdirSync(memory, { recursive: true, mode: 0o700 });    // a 0.2.17 start made it empty
        const s = start(home, cwd, 'personal', memory, false);
        const what = `made empty already ${String(madeEmptyAlready)}`;
        assert.deepEqual(readdirSync(s.memoryDir).sort(), ['MEMORY.md', 'note.md'], what);
        assert.equal(readFileSync(join(s.memoryDir, 'MEMORY.md'), 'utf8'), '- [a note](note.md)\n', what);
        if (process.platform !== 'win32') assert.equal(statSync(join(s.memoryDir, 'note.md')).mode & 0o777, 0o600, what);
        assert.deepEqual(readdirSync(old).sort(), ['MEMORY.md', 'note.md'], `${what}: copied, the old left as it was`);
        // Once the AI's memory holds something it is the AI's: another account's old memory never overwrites it.
        writeFileSync(join(s.memoryDir, 'MEMORY.md'), 'written since\n');
        keptOnAccount(home, 'other', cwd, { 'MEMORY.md': 'stale\n', 'extra.md': 'stale\n' });
        start(home, cwd, 'other', memory, false);
        assert.equal(readFileSync(join(s.memoryDir, 'MEMORY.md'), 'utf8'), 'written since\n', what);
        assert.equal(existsSync(join(s.memoryDir, 'extra.md')), false, what);
    }
});

void test('a memory directory ais.json names is never written by the carry', () => {
    const { home, cwd } = machine();
    keptOnAccount(home, 'a', cwd, { 'MEMORY.md': 'old\n' });
    const own = mkdtempSync(join(scratch, 'named-'));
    start(home, cwd, 'a', own, false);
    assert.deepEqual(readdirSync(own), []);
    // No old memory: nexus's own place is made empty, as before.
    const fresh = machine();
    const s = start(fresh.home, fresh.cwd, 'a', defaultMemoryDir(fresh.home, 'new'), false);
    assert.deepEqual(readdirSync(s.memoryDir), []);
});

void test('a carry that fails is said, and the start goes on', () => {
    const fs: AdoptFs = {
        list: (d) => (d.endsWith('/memory') && d.includes('/projects/') ? ['MEMORY.md'] : []),
        isFile: () => true,
        copy: () => { throw new Error('EACCES: permission denied'); },
    };
    const r = adoptAccountMemory('/h/.nexus/server/ais/rowan/memory', '/h', '/h/.nexus/server/harness/claude/a', ['/w'], fs);
    assert.ok('error' in r && r.error.includes('EACCES'));
    const lines: string[] = [];
    const { home, cwd } = machine();
    const old = keptOnAccount(home, 'a', cwd, { 'MEMORY.md': 'old\n' });
    const memory = defaultMemoryDir(home, 'rowan');
    mkdirSync(memory, { recursive: true });
    writeFileSync(join(memory, 'MEMORY.md'), 'x');           // not empty: nothing carried, nothing said
    const ready = prepare(['--account', 'a', '--cwd', cwd, '--memory-dir', memory], (p) => existsSync(p),
        (name) => accountOf(home, name), () => undefined, undefined,
        { home, platform: process.platform, realpath: realpathSync }, (l) => lines.push(l));
    assert.ok(!('refusal' in ready));
    assert.equal(lines.length, 0, lines.join(""));
    rmSync(join(memory, 'MEMORY.md'));
    const again = prepare(['--account', 'a', '--cwd', cwd, '--memory-dir', memory], (p) => existsSync(p),
        (name) => accountOf(home, name), () => undefined, undefined,
        { home, platform: process.platform, realpath: realpathSync }, (l) => lines.push(l));
    assert.ok(!('refusal' in again));
    assert.equal(lines.length, 1);
    assert.ok(lines[0]?.includes(`from ${old}`), lines.join(""));
});

void test('a working directory past Claude\'s 200 characters is found by its prefix', () => {
    const long = `/w/${'x'.repeat(240)}`;
    const prefix = long.replace(/[^a-zA-Z0-9]/g, '-').slice(0, 200);
    const copied: string[] = [];
    const fs: AdoptFs = {
        list: (d) => (d === '/c/projects' ? [`${prefix}-abc12`, 'other'] : d === `/c/projects/${prefix}-abc12/memory` ? ['MEMORY.md'] : []),
        isFile: () => true,
        copy: (from, to) => { copied.push(`${from} -> ${to}`); },
    };
    const r = adoptAccountMemory('/h/.nexus/server/ais/r/memory', '/h', '/c', [long], fs);
    assert.deepEqual(r, { adopted: ['MEMORY.md'], from: `/c/projects/${prefix}-abc12/memory` });
    assert.deepEqual(copied, [`/c/projects/${prefix}-abc12/memory/MEMORY.md -> /h/.nexus/server/ais/r/memory/MEMORY.md`]);
});

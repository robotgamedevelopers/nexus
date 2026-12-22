// A directory the wall grants an AI to write (its own directory, its memory directory, its temporary directory, each
// directory of the server's wall) is granted only while it is the directory itself: a link at its name, a link in its
// path, something that is no directory, or another user's directory refuses the start, with the directory and the
// reason, and is never resolved and granted as what it names. A directory moved away with a link left at its name is
// refused like any other link. First on a made-up file system; then real directories and real links in a scratch
// directory of the test's own, through each place the driver grants one: the start (run.ts prepare), the memory
// (memory.ts openMemoryDir), the wall (wall.ts wallOptions) and the check (check.ts).
import assert from 'node:assert/strict';
import { mkdirSync, mkdtempSync, type PathLike, realpathSync, renameSync, rmSync, symlinkSync, unlinkSync, writeFileSync } from 'node:fs';
import { createRequire, syncBuiltinESMExports } from 'node:module';
import { tmpdir } from 'node:os';
import { join } from 'node:path';
import { after, test } from 'node:test';

import { checkStart, type CheckSystem } from '../../src/check.js';
import { kMeasuredClaude, type VersionRun } from '../../src/claude.js';
import { grantRoot, isOwnRealPath, kGrantRootRule, realRootFs, type RootFs } from '../../src/grant-root.js';
import { openMemoryDir, realMemoryFs, type MemoryFs } from '../../src/memory.js';
import { prepare, type Place } from '../../src/run.js';
import { limitOf, wallOptions } from '../../src/wall.js';

// Outside the driver's own directory, which the wall protects (its programs).
const scratch = realpathSync.native(mkdtempSync(join(tmpdir(), 'grant-root-unit-')));
after(() => { rmSync(scratch, { recursive: true, force: true }); });

const measured = (): VersionRun => ({ status: 0, out: `${kMeasuredClaude} (Claude Code)\n` });

void test('a path is its own real path when it resolves to itself; on macOS through the system\'s own links and in any case', () => {
    assert.ok(isOwnRealPath('/w/emma', '/w/emma', 'linux'));
    assert.ok(!isOwnRealPath('/w/emma', '/w/other', 'linux'));
    assert.ok(!isOwnRealPath('/w/emma', '/w/other', 'darwin'));
    for (const [named, real] of [['/tmp/x', '/private/tmp/x'], ['/var/folders/a/T/x', '/private/var/folders/a/T/x'],
        ['/etc/x', '/private/etc/x'], ['/tmp', '/private/tmp'], ['/Users/u/work', '/Users/u/Work']] as const) {
        assert.ok(isOwnRealPath(named, real, 'darwin'), named);
        assert.ok(!isOwnRealPath(named, real, 'linux'), `${named} on Linux`);
    }
    for (const [named, real] of [['/tmpx/a', '/private/tmpx/a'], ['/Users/u/tmp', '/private/Users/u/tmp'],
        ['/tmp/x', '/private/tmp/y'], ['/tmp/x', '/private/var/x']] as const) {
        assert.ok(!isOwnRealPath(named, real, 'darwin'), named);
    }
});

/** A made-up file system: what stands at each path (its kind, owner and, for a link, where it leads). */
function made(entries: Record<string, { kind: 'dir' | 'file' | 'link'; uid?: number; to?: string }>, platform = 'linux'): RootFs {
    const resolve = (p: string, depth = 0): string => {
        if (depth > 8) throw Object.assign(new Error('ELOOP'), { code: 'ELOOP' });
        // The longest prefix that is a link leads on.
        const parts = p.split('/').filter((x) => x !== '');
        for (let i = 1; i <= parts.length; i++) {
            const prefix = `/${parts.slice(0, i).join('/')}`;
            const e = entries[prefix];
            if (e?.kind === 'link') return resolve([e.to ?? '', ...parts.slice(i)].join('/'), depth + 1);
        }
        if (entries[p] === undefined) throw Object.assign(new Error('ENOENT'), { code: 'ENOENT' });
        return p;
    };
    return {
        platform, uid: 501, realpath: (p) => resolve(p),
        lstat: (p) => {
            // What stands at the name itself, its parent resolved (as lstat does).
            const cut = p.lastIndexOf('/');
            const parent = (() => { try { return resolve(p.slice(0, cut) || '/'); } catch { return p.slice(0, cut); } })();
            const e = entries[p] ?? entries[`${parent}${p.slice(cut)}`];
            return e === undefined ? undefined
                : { isDirectory: () => e.kind === 'dir', isSymbolicLink: () => e.kind === 'link', uid: e.uid ?? 501 };
        },
    };
}

void test('a grant root is the directory itself: a link, a path that resolves elsewhere, a file and another user\'s are each refused', () => {
    const fs = made({
        '/w/emma': { kind: 'dir' }, '/person/files': { kind: 'dir' }, '/person/files/emma': { kind: 'dir' },
        '/w/link': { kind: 'link', to: '/person/files' }, '/above': { kind: 'link', to: '/person/files' },
        '/w/dangling': { kind: 'link', to: '/nowhere' }, '/w/file': { kind: 'file' }, '/w/roots': { kind: 'dir', uid: 0 },
    });
    assert.deepEqual(grantRoot('/w/emma', fs), { real: '/w/emma' });
    assert.deepEqual(grantRoot('/w/emma/', fs), { real: '/w/emma' });
    assert.deepEqual(grantRoot('/w/link', fs), { why: 'is a symbolic link (to /person/files)' });
    assert.deepEqual(grantRoot('/w/dangling', fs), { why: 'is a symbolic link (to nothing that is there)' });
    assert.deepEqual(grantRoot('/above/emma', fs), { why: 'is not its own real path (it is /person/files/emma: a link stands in its path)' });
    assert.deepEqual(grantRoot('/w/file', fs), { why: 'is not a directory' });
    assert.deepEqual(grantRoot('/w/roots', fs), { why: 'belongs to another user (uid 0), not the person nexus runs as' });
    assert.deepEqual(grantRoot('/w/gone', fs), { missing: true });
    // macOS: the system's own links are the same directory, and what is granted is the real path.
    const mac = made({ '/tmp': { kind: 'link', to: '/private/tmp' }, '/private': { kind: 'dir', uid: 0 }, '/private/tmp': { kind: 'dir', uid: 0 }, '/private/tmp/job': { kind: 'dir' },
        '/private/tmp/l': { kind: 'link', to: '/Users/u' }, '/Users/u': { kind: 'dir' } }, 'darwin');
    assert.deepEqual(grantRoot('/tmp/job', mac), { real: '/private/tmp/job' });
    assert.deepEqual(grantRoot('/tmp/l', mac), { why: 'is a symbolic link (to /Users/u)' });
    assert.deepEqual(grantRoot('/tmp/job', { ...mac, platform: 'linux' }), { why: 'is not its own real path (it is /private/tmp/job: a link stands in its path)' });
});

void test('what stands at the name is looked at first: a link to the same name in another case is refused, not compared', () => {
    // A volume that tells case apart: /w/Mem is a link to /w/mem, which the case-blind compare alone would take for it.
    const mac = made({ '/w': { kind: 'dir' }, '/w/mem': { kind: 'dir' }, '/w/Mem': { kind: 'link', to: '/w/mem' } }, 'darwin');
    assert.deepEqual(grantRoot('/w/Mem', mac), { why: 'is a symbolic link (to /w/mem)' });
    assert.deepEqual(grantRoot('/w/mem', mac), { real: '/w/mem' });
    // And a link in its path that differs only in case: /w/x is a link to /w/X, so /w/x/own is not its own real path.
    const path = made({ '/w': { kind: 'dir' }, '/w/X': { kind: 'dir' }, '/w/X/own': { kind: 'dir' }, '/w/x': { kind: 'link', to: '/w/X' },
        '/w/Y': { kind: 'dir' }, '/w/Y/own': { kind: 'dir' } }, 'darwin');
    assert.deepEqual(grantRoot('/w/x/own', path), { why: 'is not its own real path (it is /w/X/own: a link stands in its path)' });
    // A link in a component of the same case that leads into a directory spelled in another case: /w/p is a directory,
    // /w/p/q a link to /w/P/q, so /w/p/q/r is not its own real path either.
    const same = made({ '/w': { kind: 'dir' }, '/w/p': { kind: 'dir' }, '/w/P': { kind: 'dir' }, '/w/P/q': { kind: 'dir' },
        '/w/P/q/r': { kind: 'dir' }, '/w/p/q': { kind: 'link', to: '/w/P/q' } }, 'darwin');
    assert.deepEqual(grantRoot('/w/p/q/r', same), { why: 'is not its own real path (it is /w/P/q/r: a link stands in its path)' });
    assert.deepEqual(grantRoot('/w/P/q/r', same), { real: '/w/P/q/r' });
    // On a volume that ignores case the name in another case is the same entry, no link: granted as its real path.
    const blind: RootFs = { ...path, lstat: (p) => path.lstat(p.replace('/w/y', '/w/Y')),
        realpath: (p) => path.realpath(p.replace('/w/y', '/w/Y')) };
    assert.deepEqual(grantRoot('/w/y/own', blind), { real: '/w/Y/own' });
});

/** Real directories: a home, a work root with emma's directory, her memory and temporary directory, and the person's own files. */
function machine(name: string): { home: string; emma: string; memory: string; tmp: string; person: string; held: string; place: Place;
    account: { name: string; dir: string; configDir: string; token: string } } {
    const base = join(scratch, name);
    const home = join(base, 'home'), emma = join(base, 'work', 'emma'), tmp = join(base, 'tmp', 'nexus-ai-emma-1');
    const memory = join(home, '.nexus/server/ais/emma/memory'), person = join(base, 'person'), held = join(base, 'held');
    for (const d of [join(home, '.nexus/server/accounts/a'), join(home, '.nexus/server/harness/claude/a'), emma, tmp, memory, person, held]) {
        mkdirSync(d, { recursive: true });
    }
    const place: Place = { home, platform: process.platform, realpath: realRootFs.realpath, lstat: realRootFs.lstat,
        ...(realRootFs.uid === undefined ? {} : { uid: realRootFs.uid }), tmp };
    return { home, emma, memory, tmp, person, held, place,
        account: { name: 'a', dir: join(home, '.nexus/server/accounts/a'), configDir: join(home, '.nexus/server/harness/claude/a'), token: 'not-a-token' } };
}

/** `dir` moved into `held` and a link to `to` left at its name: what an AI that wrote `dir` could once do. */
function swap(dir: string, held: string, to: string): () => void {
    const kept = join(held, `moved-${String(Math.abs(dir.length))}-${dir.slice(dir.lastIndexOf('/') + 1)}`);
    renameSync(dir, kept);
    symlinkSync(to, dir);
    return () => { unlinkSync(dir); renameSync(kept, dir); };
}

void test('the start refuses a walled AI whose directory, memory or temporary directory is not the directory itself', () => {
    const m = machine('start');
    const start = (more: string[] = [], place: Place = m.place) => prepare(['--account', 'a', '--claude', '/opt/claude', '--cwd', m.emma,
        '--memory-dir', m.memory, ...more], () => true, () => m.account, () => undefined, undefined, place, measured);
    const cause = (r: ReturnType<typeof prepare>): string => {
        assert.ok('refusal' in r, JSON.stringify(r));
        const e = r.refusal[1];
        assert.ok(e?.kind === 'error' && e.code === 'other');
        return `${e.cause} | ${e.fix}`;
    };
    for (const limited of [[], ['--limit', 'cwd']]) {
        const ok = start(limited);
        assert.ok('args' in ok && ok.args.cwd === m.emma && ok.args.memoryDir === m.memory, JSON.stringify(ok));

        let back = swap(m.emma, m.held, m.person);
        assert.equal(cause(start(limited)), `this AI's directory ${m.emma} is a symbolic link (to ${m.person}): ${kGrantRootRule} | put the `
            + 'directory itself at that name, or name the real directory as its "dir" in ais.json (docs/accounts.md), and start it again');
        back();

        back = swap(m.memory, m.emma, m.person);
        assert.equal(cause(start(limited)), `the AI's memory directory ${m.memory} is a symbolic link (to ${m.person}): ${kGrantRootRule} | put `
            + 'the directory itself at that name, or name the real directory as its "memory" in ais.json (docs/accounts.md), and start it again');
        back();

        back = swap(m.tmp, m.emma, m.person);
        assert.equal(cause(start(limited)), `this AI's temporary directory ${m.tmp} is a symbolic link (to ${m.person}): ${kGrantRootRule} | `
            + 'remove what stands at that name (nexus-server makes that directory, for the AI alone) and start it again');
        back();

        assert.match(cause(start(limited, { ...m.place, tmp: '' })), /^this AI was given no temporary directory of its own \(TMPDIR\), and it is not left to the login's \| /);
        assert.match(cause(start(limited, { ...m.place, tmp: join(m.tmp, 'gone') })), /temporary directory .*gone is not there/);
    }
    // A link in the path, and something that is no directory.
    symlinkSync(join(scratch, 'start', 'work'), join(scratch, 'start', 'above'));
    const through = prepare(['--account', 'a', '--claude', '/opt/claude', '--cwd', join(scratch, 'start', 'above', 'emma')], () => true,
        () => m.account, () => undefined, undefined, m.place, measured);
    assert.match(cause(through), /above\/emma is not its own real path \(it is .*\/work\/emma: a link stands in its path\)/);
    writeFileSync(join(m.held, 'file'), 'x');
    const file = prepare(['--account', 'a', '--claude', '/opt/claude', '--cwd', join(m.held, 'file')], () => true,
        () => m.account, () => undefined, undefined, m.place, measured);
    assert.match(cause(file), /held\/file is not a directory: /);
    // The admin has no wall: its directories are as it names them.
    const back = swap(m.emma, m.held, m.person);
    const admin = start(['--no-sandbox'], { ...m.place, tmp: '' });
    assert.ok('args' in admin && admin.args.cwd === m.emma, JSON.stringify(admin));
    back();
});

void test('the memory directory is the directory itself, made or found; a link at its name is never followed or made through', () => {
    const m = machine('memory');
    assert.deepEqual(openMemoryDir(m.memory, m.home), { dir: m.memory });
    const back = swap(m.memory, m.emma, m.person);
    const linked = openMemoryDir(m.memory, m.home);
    assert.ok('cause' in linked && linked.cause === `the AI's memory directory ${m.memory} is a symbolic link (to ${m.person}): ${kGrantRootRule}`
        && linked.fix.includes('"memory"'), JSON.stringify(linked));
    back();
    // nexus's own place for it, not made yet, with a link to nothing at its name: refused, and nothing is made through it.
    const fresh = join(m.home, '.nexus/server/ais/fresh/memory');
    mkdirSync(join(m.home, '.nexus/server/ais/fresh'));
    symlinkSync(join(m.person, 'not-made'), fresh);
    const dangling = openMemoryDir(fresh, m.home);
    assert.ok('cause' in dangling && dangling.cause.includes('is a symbolic link (to nothing that is there)'), JSON.stringify(dangling));
    assert.throws(() => realpathSync(join(m.person, 'not-made')), 'nothing was made where the link leads');
    // A link in its path.
    symlinkSync(join(m.home, '.nexus/server/ais/emma'), join(m.person, 'emma'));
    const through = openMemoryDir(join(m.person, 'emma', 'memory'), m.home);
    assert.ok('cause' in through && through.cause.includes('is not its own real path'), JSON.stringify(through));
    // Another user's.
    const others = openMemoryDir(m.memory, m.home, true, { realpath: realRootFs.realpath, isDirectory: () => true, mkdir: () => undefined,
        ownedByOther: () => false, roots: { ...realRootFs, uid: (realRootFs.uid ?? 0) + 1 } });
    assert.ok('cause' in others && others.cause.includes('belongs to another user'), JSON.stringify(others));
});

void test('the wall is built only on directories that are themselves, and writes no temporary directory but the AI\'s own', () => {
    const m = machine('wall');
    const env = { PATH: '/usr/bin:/bin', TMPDIR: m.tmp };
    const wall = (limited: boolean, e: Record<string, string | undefined> = env, memory: string | undefined = m.memory) =>
        wallOptions(m.account, m.home, m.emma, () => undefined, 1, e, { hook: true }, limited, [], [], [], memory);
    for (const limited of [true, false]) {
        const write = wall(limited).sandbox.filesystem?.allowWrite ?? [];
        assert.ok(write.includes(m.emma) && write.includes(m.memory) && write.includes(m.tmp), JSON.stringify(write));
        for (const shared of [tmpdir(), realpathSync(tmpdir()), '/tmp', '/private/tmp', '/var/tmp']) {
            assert.ok(!write.includes(shared), `${shared} is not written: ${JSON.stringify(write)}`);
        }

        let back = swap(m.emma, m.held, m.person);
        assert.throws(() => wall(limited), new RegExp(`^Error: The AI's directory ${m.emma} is a symbolic link \\(to ${m.person}\\): the wall grants a directory only as itself`));
        back();
        back = swap(m.memory, m.emma, m.person);
        assert.throws(() => wall(limited), new RegExp(`^Error: The AI's memory directory ${m.memory} is a symbolic link \\(to ${m.person}\\): `));
        back();
        back = swap(m.tmp, m.emma, m.person);
        assert.throws(() => wall(limited), new RegExp(`^Error: The AI's temporary directory ${m.tmp} is a symbolic link \\(to ${m.person}\\): `));
        back();
        // None named, or one that is not there: no start, and never the login's own.
        assert.throws(() => wall(limited, { PATH: '/usr/bin:/bin' }), /was given no temporary directory of its own \(TMPDIR\), and it is not left to the login's/);
        assert.throws(() => wall(limited, { PATH: '/usr/bin:/bin', TMPDIR: '' }), /was given no temporary directory of its own/);
        assert.throws(() => wall(limited, { PATH: '/usr/bin:/bin', TMPDIR: join(m.tmp, 'gone') }), /temporary directory .*gone is not there/);
    }
    // Held to the server's wall (not limited): each directory it names to write is itself too.
    const shared = join(scratch, 'wall', 'work', 'shared');
    mkdirSync(shared);
    const walled = { ...env, NEXUS_WALL_READ: `${m.emma}:${shared}`, NEXUS_WALL_WRITE: `${m.emma}:${shared}:${m.tmp}` };
    assert.ok(wall(false, walled).sandbox.filesystem?.allowWrite?.includes(shared));
    const back = swap(shared, m.emma, m.person);
    assert.throws(() => wall(false, walled), new RegExp(`^Error: The wall's directory ${shared} is a symbolic link \\(to ${m.person}\\): `));
    back();
    // limitOf names no temporary directory when it is given none: never os.tmpdir().
    const none = limitOf(m.home, m.emma, m.account.configDir, [], process.platform, { PATH: '/usr/bin:/bin' }, '/n/bin/node');
    assert.deepEqual(none.allowWrite, [m.emma]);
});

void test('the check refuses what the start would: a walled AI\'s directory or memory that is not the directory itself', async () => {
    const home = '/Users/person';
    const sys = (links: Record<string, string>): CheckSystem => ({
        platform: 'linux', arch: 'x64', home,
        realpath: (p) => links[p] ?? p, listDir: () => undefined, exists: () => true,
        executable: () => undefined, readGrant: () => ({ mode: 0o600, text: '' }),
        runVersion: () => Promise.resolve(measured()), runHelper: () => Promise.resolve({ status: 0, out: '' }),
        tools: () => Promise.resolve([]),
    });
    const find = () => ({ name: 'main', dir: `${home}/.nexus/server/accounts/main`, configDir: `${home}/.nexus/server/harness/claude/main`, token: 't' });
    const run = async (links: Record<string, string>, more: string[] = []) =>
        (await checkStart(['--account', 'main', '--claude', '/opt/claude', '--cwd', '/work/emma', '--memory-dir', '/kept/memory', ...more, '--check'],
            sys(links), find))[1];
    assert.deepEqual(await run({}), { kind: 'ready' });
    for (const limited of [[], ['--limit', 'cwd']]) {
        const cwd = await run({ '/work/emma': '/person/files' }, limited);
        assert.ok(cwd?.kind === 'error' && cwd.check === (limited.length > 0 ? 'limit' : 'cwd')
            && cwd.cause === `this AI's directory /work/emma is not its own real path (it is /person/files: a link stands in its path): ${kGrantRootRule}`,
            JSON.stringify(cwd));
        const memory = await run({ '/kept/memory': '/person/files' }, limited);
        assert.ok(memory?.kind === 'error' && memory.check === 'definition'
            && memory.cause === `the AI's memory directory /kept/memory is not its own real path (it is /person/files: a link stands in its path): ${kGrantRootRule}`,
            JSON.stringify(memory));
    }
    assert.deepEqual(await run({ '/work/emma': '/person/files', '/kept/memory': '/person/files' }, ['--no-sandbox']), { kind: 'ready' },
        'the admin has no wall');
});

// Each grant root is looked at once per start, and what that look found is what the wall grants. Another process may
// change the name at any moment, so the tests below have one look at a time find another directory, as if a link had
// stood at the name for that look alone: the k-th look at the name, for every k up to the number of looks a start
// makes. Whichever look it is, the start is refused or grants the directory itself; it never grants the other one.

/** node:fs itself, whose realpathSync the tests below replace for a time (syncBuiltinESMExports hands it on to every
 * module that imported it, the driver's among them). */
const cjsFs = createRequire(import.meta.url)('node:fs') as { realpathSync: typeof realpathSync };

/** Each look at `name` through fs.realpathSync (and its .native, which grant-root.ts uses), while `run` runs: the
 * k-th finds `elsewhere`. With k 0, none does: the count of looks a start makes. */
function lookedAt<T>(name: string, elsewhere: string, k: number, run: () => T): { looks: number; result?: T; error?: unknown } {
    const plain = cjsFs.realpathSync;
    let looks = 0;
    const flipped = (p: PathLike): boolean => String(p).replace(/\/+$/, '') === name && ++looks === k;
    cjsFs.realpathSync = Object.assign((p: PathLike): string => (flipped(p) ? elsewhere : plain(p)),
        { native: (p: PathLike): string => (flipped(p) ? elsewhere : plain.native(p)) }) as typeof realpathSync;
    syncBuiltinESMExports();
    try {
        const result = run();
        return { looks, result };
    } catch (error) {
        return { looks, error };
    } finally {
        cjsFs.realpathSync = plain;
        syncBuiltinESMExports();
    }
}

void test('the memory directory is granted as its one look found it, whichever look finds another directory', () => {
    const m = machine('memory-looks');
    let looks = 0, k = 0;
    const flip = (f: (p: string) => string) => (p: string): string => (p === m.memory && ++looks === k ? m.person : f(p));
    const fs: MemoryFs = { ...realMemoryFs, realpath: flip((p) => realMemoryFs.realpath(p)), roots: { ...realRootFs, realpath: flip(realRootFs.realpath) } };
    assert.deepEqual(openMemoryDir(m.memory, m.home, true, fs), { dir: m.memory });
    const n = looks;
    assert.ok(n >= 1, String(n));
    for (k = 1; k <= n; k++) {
        looks = 0;
        const r = openMemoryDir(m.memory, m.home, true, fs);
        assert.ok('cause' in r || r.dir === m.memory, `look ${String(k)} of ${String(n)}: ${JSON.stringify(r)}`);
    }
});

void test('the wall grants each directory as its one look found it, whichever look finds another directory', () => {
    const m = machine('wall-looks');
    const shared = join(scratch, 'wall-looks', 'work', 'shared'), written = join(scratch, 'wall-looks', 'work', 'written');
    const read = join(scratch, 'wall-looks', 'work', 'read');
    for (const d of [shared, written, read]) mkdirSync(d);
    const env = { PATH: '/usr/bin:/bin', TMPDIR: m.tmp, NEXUS_WALL_READ: `${m.emma}:${shared}:${m.tmp}`,
        NEXUS_WALL_WRITE: `${m.emma}:${shared}:${m.tmp}` };
    const granted = (o: ReturnType<typeof wallOptions>): string[] => [...(o.sandbox.filesystem?.allowWrite ?? []),
        ...(o.sandbox.filesystem?.allowRead ?? []), ...((o as { additionalDirectories?: string[] }).additionalDirectories ?? [])];
    const elsewhere = realpathSync.native(m.person);
    const wrong: string[] = [];
    for (const limited of [false, true]) {
        const wall = () => wallOptions(m.account, m.home, m.emma, () => undefined, 1, env, { hook: true }, limited, [], [written], [read], m.memory);
        const names = [m.emma, m.memory, m.tmp, written, read, ...(limited ? [] : [shared])];
        for (const name of names) {
            const plain = lookedAt(name, elsewhere, 0, wall);
            assert.ok(plain.error === undefined, `${name}: ${String(plain.error)}`);
            assert.ok(plain.result !== undefined && granted(plain.result).includes(name), name);
            assert.ok(plain.looks >= 1, `${name} is looked at`);
            for (let k = 1; k <= plain.looks; k++) {
                const r = lookedAt(name, elsewhere, k, wall);
                const wide = r.result === undefined ? [] : granted(r.result).filter((p) => p === elsewhere || p.startsWith(`${elsewhere}/`));
                if (wide.length > 0) wrong.push(`${limited ? 'limited, ' : ''}${name}, look ${String(k)} of ${String(plain.looks)}`);
            }
        }
    }
    assert.deepEqual(wrong, [], 'each start that granted the other directory');
});

void test('a read of the server\'s wall is read as its one look found it, and never onto the floor', () => {
    const m = machine('reads');
    const floor = [join(m.home, '.gnupg'), join(m.home, '.config', 'gcloud'), join(m.home, '.codex')];
    for (const d of floor) mkdirSync(d, { recursive: true });
    const docs = join(scratch, 'reads', 'work', 'docs');
    mkdirSync(docs);
    const links = floor.map((d, i) => {
        const l = join(scratch, 'reads', 'work', `read-${String(i)}`);
        symlinkSync(d, l);
        return l;
    });
    const env = { PATH: '/usr/bin:/bin', TMPDIR: m.tmp, NEXUS_WALL_READ: [m.emma, docs, ...links].join(':'),
        NEXUS_WALL_WRITE: [m.emma, m.tmp].join(':') };
    const wall = () => wallOptions(m.account, m.home, m.emma, () => undefined, 1, env, { hook: true }, false, [], [], [], m.memory);
    const read = (o: ReturnType<typeof wallOptions>): string[] => [...(o.sandbox.filesystem?.allowRead ?? []),
        ...(o.sandbox.filesystem?.allowWrite ?? [])];
    const onFloor = (ps: string[]): string[] => ps.filter((p) => floor.some((f) => p === f || p.startsWith(`${f}/`)));
    const plain = read(wall());
    assert.ok(plain.includes(docs), JSON.stringify(plain));
    assert.deepEqual(onFloor(plain), [], 'a link at a read\'s name onto the floor');
    const n = lookedAt(docs, floor[0] ?? '', 0, wall).looks;
    assert.ok(n >= 1);
    for (let k = 1; k <= n; k++) {
        const r = lookedAt(docs, floor[0] ?? '', k, wall);
        assert.deepEqual(r.result === undefined ? [] : onFloor(read(r.result)), [], `look ${String(k)} of ${String(n)}`);
    }
});

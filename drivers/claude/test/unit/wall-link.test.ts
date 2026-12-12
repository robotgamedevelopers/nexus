// An AI's configured directories (ais.json writable_dirs and readable_dirs, the driver's --write-dir and --read-dir):
// the server checked each by its name, and a link put in its place since (by whoever writes its parent) would make the
// wall grant the link's target. Each is granted only as its own real path; a link, or one in its path, is refused.
// Real directories and real links in a scratch directory of the test's own.
import assert from 'node:assert/strict';
import { mkdirSync, mkdtempSync, readFileSync, realpathSync, rmSync, symlinkSync } from 'node:fs';
import { tmpdir } from 'node:os';
import { join } from 'node:path';
import { after, test } from 'node:test';

import { kMeasuredClaude } from '../../src/claude.js';
import { prepare } from '../../src/run.js';
import { configuredDirRefusal, wallOptions } from '../../src/wall.js';

// Outside the driver's own directory, which the wall protects (its programs).
const scratch = realpathSync(mkdtempSync(join(tmpdir(), 'wall-link-unit-')));
after(() => { rmSync(scratch, { recursive: true, force: true }); });

void test('a configured directory that is a link is refused, whatever it names', () => {
    const home = join(scratch, 'home'), cwd = join(scratch, 'work', 'emma'), other = join(scratch, 'work', 'other');
    const plain = join(scratch, 'work', 'shared');
    for (const d of [join(home, 'Documents'), join(home, '.nexus/server/harness/claude/a'), cwd, join(other, 'sub'), plain]) {
        mkdirSync(d, { recursive: true });
    }
    const links = join(scratch, 'links');
    mkdirSync(links);
    symlinkSync(join(home, 'Documents'), join(links, 'docs'));
    symlinkSync(other, join(links, 'other'));
    symlinkSync(join(scratch, 'work'), join(links, 'above'));
    const account = { name: 'a', dir: join(home, '.nexus/server/accounts/a'), configDir: join(home, '.nexus/server/harness/claude/a'),
        token: 'not-a-token' };
    const start = (writeDirs: string[], readDirs: string[]) =>
        wallOptions(account, home, cwd, () => undefined, 1, { PATH: '/usr/bin:/bin', NEXUS_AI_WRITERS: JSON.stringify([cwd]),
            NEXUS_AI_OTHER_WRITERS: '[]' }, { hook: true }, true, [], writeDirs, readDirs);
    for (const bad of [join(links, 'docs'), join(links, 'other'), join(links, 'other', 'sub'), join(links, 'above', 'shared')]) {
        assert.throws(() => start([bad], []), /not its own real path/, `--write-dir ${bad}`);
        assert.throws(() => start([], [bad]), /not its own real path/, `--read-dir ${bad}`);
    }
    const o = start([plain], [join(other, 'sub')]);
    assert.ok(o.sandbox.filesystem?.allowWrite?.includes(plain), 'a plain directory is written');
});

// The floor's one list (policy/wall_floor.txt), read here whatever this layer's copy says: every entry is refused, named
// directly or inside, and on macOS in another case. And a directory inside one an AI writes (NEXUS_AI_WRITERS, the list
// the server and the launcher hand on: emma's directory as ais.json names it) is refused.
void test('every floor entry, in any case, and a directory inside one an AI writes, is refused', () => {
    const floor = readFileSync(join(process.cwd(), '..', '..', 'policy', 'wall_floor.txt'), 'utf8').split('\n')
        .map((l) => l.trim()).filter((l) => l !== '' && !l.startsWith('#'));
    assert.ok(floor.length >= 20, `${floor.length} places`);
    const home = join(scratch, 'floor-home');
    for (const place of floor) {
        mkdirSync(join(home, place, 'in'), { recursive: true });
        for (const p of [join(home, place), join(home, place, 'in')]) {
            assert.match(configuredDirRefusal(p, home, {}) ?? '', /which no AI's wall reaches/, p);
        }
        if (process.platform === 'darwin') {
            assert.ok(configuredDirRefusal(join(home, place.toUpperCase()), home, {}) !== undefined, place.toUpperCase());
        }
    }
    const emma = join(scratch, 'work2', 'emma');
    mkdirSync(join(emma, 'shared'), { recursive: true });
    assert.match(configuredDirRefusal(join(emma, 'shared'), home, { NEXUS_AI_WRITERS: JSON.stringify(['/x', emma]) }) ?? '',
        new RegExp(`inside ${emma}`));
    if (process.platform === 'darwin') {
        assert.ok(configuredDirRefusal(join(emma, 'shared'), home, { NEXUS_AI_WRITERS: JSON.stringify([emma.toUpperCase()]) }) !== undefined);
    }
    assert.equal(configuredDirRefusal(join(emma, 'shared'), home, { NEXUS_AI_WRITERS: JSON.stringify([join(scratch, 'elsewhere')]) }), undefined);
    const account = { name: 'a', dir: join(home, '.nexus/server/accounts/a'), configDir: join(home, '.nexus/server/harness/claude/a'),
        token: 'not-a-token' };
    const cwd = join(scratch, 'work2', 'review');
    mkdirSync(cwd, { recursive: true });
    assert.throws(() => wallOptions(account, home, cwd, () => undefined, 1, { PATH: '/usr/bin:/bin', NEXUS_AI_WRITERS: JSON.stringify([emma]) },
        { hook: true }, true, [], [], [join(emma, 'shared')]), /inside/);
    assert.throws(() => wallOptions(account, home, cwd, () => undefined, 1, { PATH: '/usr/bin:/bin',
        NEXUS_AI_WRITERS: '["/x"]', NEXUS_AI_OTHER_WRITERS: '[]' }, { hook: true }, true, [], [join(home, '.gnupg')], []),
        /which no AI's wall reaches/);
});

// A directory written is none of the directories another AI writes (NEXUS_AI_OTHER_WRITERS), nor holds one: this AI
// could rename that one and leave a link. Without the lists the launcher hands on (missing, empty, not JSON), nothing
// is granted; a path with a colon is kept whole.
void test('a directory written is or holds no other AI\'s writer, and without the lists nothing is granted', () => {
    const home = join(scratch, 'w3-home'), work = join(scratch, 'w3'), emma = join(work, 'emma'), plain = join(work, 'plain');
    const colon = join(work, 'co:lon');
    for (const d of [home, emma, plain, join(colon, 'sub')]) mkdirSync(d, { recursive: true });
    const env = { NEXUS_AI_WRITERS: JSON.stringify([emma, colon]), NEXUS_AI_OTHER_WRITERS: JSON.stringify([emma, colon]) };
    const r = (d: string, forWrite: boolean, e: Record<string, string | undefined> = env) =>
        configuredDirRefusal(d, home, e, realpathSync.native, process.platform, forWrite);
    assert.match(r(emma, true) ?? '', /^is .*another AI writes/);
    assert.match(r(work, true) ?? '', /^holds .*another AI writes/);
    assert.equal(r(emma, false), undefined, 'read, another AI\'s directory is granted');
    assert.equal(r(plain, true), undefined);
    assert.match(r(join(colon, 'sub'), false) ?? '', /inside .*co:lon/);
    for (const writers of [undefined, '', '[]', 'not json', `${emma}:${plain}`]) {
        assert.match(r(plain, false, { NEXUS_AI_WRITERS: writers, NEXUS_AI_OTHER_WRITERS: '[]' }) ?? '',
            /no list of the directories AIs write/, String(writers));
    }
    for (const others of [undefined, '', 'not json']) {
        assert.match(r(plain, true, { NEXUS_AI_WRITERS: '["/x"]', NEXUS_AI_OTHER_WRITERS: others }) ?? '',
            /no list of the directories other AIs write/, String(others));
    }
});

// A limited AI's own directory must be its own real path: a link is refused at the start, never resolved and granted.
void test('a limited AI whose directory is a link is not started', () => {
    const real = join(scratch, 'cwd-real');
    mkdirSync(real, { recursive: true });
    symlinkSync(real, join(scratch, 'cwd-link'));
    const place = { home: join(scratch, 'cwd-home'), platform: 'linux', realpath: (p: string) => realpathSync.native(p) };
    const findAny = (name: string) => ({ name, dir: '/h/a', configDir: '/h/c', token: 't' });
    const run = (cwd: string) => prepare(['--account', 'ready', '--cwd', cwd, '--limit', 'cwd'], () => true, findAny,
        () => undefined, undefined, place, () => ({ status: 0, out: `${kMeasuredClaude} (Claude Code)\n` }), () => '/bin/claude');
    const linked = run(join(scratch, 'cwd-link'));
    assert.ok('refusal' in linked && JSON.stringify(linked.refusal).includes('not its own real path'), JSON.stringify(linked));
    const plain = run(real);
    assert.ok(!('refusal' in plain) || !JSON.stringify(plain.refusal).includes('not its own real path'), JSON.stringify(plain));
});

// Nested directories written by two AIs: B's inside A's is refused, and A's holding B's. A writer spelled in another
// Unicode normalization is the directory on disk (macOS). And the path checked is the path granted: the wall names the
// configured directory as checked, never a second resolution of it.
void test('nested directories written, a writer in NFD, and the checked path granted', () => {
    const home = join(scratch, 'w4-home'), x = join(scratch, 'w4', 'x');
    mkdirSync(join(x, 'b'), { recursive: true });
    mkdirSync(home, { recursive: true });
    const r = (d: string, writers: string[], others: string[]) => configuredDirRefusal(d, home,
        { NEXUS_AI_WRITERS: JSON.stringify(writers), NEXUS_AI_OTHER_WRITERS: JSON.stringify(others) },
        realpathSync.native, process.platform, true);
    assert.match(r(join(x, 'b'), [x], [x]) ?? '', /inside /);
    assert.match(r(x, [join(x, 'b')], [join(x, 'b')]) ?? '', /^holds /);
    if (process.platform === 'darwin') {
        const nfc = join(scratch, 'w4', 'café');
        mkdirSync(join(nfc, 'in'), { recursive: true });
        assert.match(r(join(nfc, 'in'), [join(scratch, 'w4', 'café')], []) ?? '', /inside /);
    }
    const account = { name: 'a', dir: join(home, '.nexus/server/accounts/a'), configDir: join(home, '.nexus/server/harness/claude/a'),
        token: 'not-a-token' };
    const cwd = join(scratch, 'w4', 'review');
    mkdirSync(cwd, { recursive: true });
    const o = wallOptions(account, home, cwd, () => undefined, 1, { PATH: '/usr/bin:/bin', NEXUS_AI_WRITERS: JSON.stringify([cwd]),
        NEXUS_AI_OTHER_WRITERS: '[]' }, { hook: true }, true, [], [`${join(scratch, 'w4', 'x', 'b')}/`], []);
    assert.ok(o.sandbox.filesystem?.allowWrite?.includes(join(scratch, 'w4', 'x', 'b')), 'the checked path is the one granted');
});

// The AI's own line's write directory /D: handed on among the writers, kept out of the others'. /D/a inside it is
// refused (another AI on the line could rename it); /D the AI may write. A writer named with a trailing slash counts.
void test('a directory inside the AI\'s own line\'s write directory is refused', () => {
    const home = join(scratch, 'w5-home'), d = join(scratch, 'w5', 'line-d');
    mkdirSync(join(d, 'a'), { recursive: true });
    mkdirSync(home, { recursive: true });
    const q = join(scratch, 'w5', 'line-q');
    mkdirSync(join(q, 'f'), { recursive: true });
    const own = JSON.stringify([d, join(q, 'f')]);
    const env = { NEXUS_AI_WRITERS: JSON.stringify([`${d}/`, join(q, 'f')]), NEXUS_AI_OTHER_WRITERS: own,
        NEXUS_AI_OWN_WRITERS: own };
    for (const forWrite of [false, true]) {
        assert.match(configuredDirRefusal(join(d, 'a'), home, env, realpathSync.native, process.platform, forWrite) ?? '',
            /inside /, String(forWrite));
    }
    assert.equal(configuredDirRefusal(d, home, env, realpathSync.native, process.platform, true), undefined);
    // A directory holding its own line's /Q/f is refused: the other AIs on the line open it by name.
    assert.match(configuredDirRefusal(q, home, env, realpathSync.native, process.platform, true) ?? '', /^holds /);
});

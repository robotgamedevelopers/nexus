// An AI's configured directories (ais.json writable_dirs and readable_dirs, the driver's --write-dir and --read-dir):
// the server checked each by its name, and a link put in its place since (by whoever writes its parent) would make the
// wall grant the link's target. Each is granted only as its own real path; a link, or one in its path, is refused.
// Real directories and real links in a scratch directory of the test's own.
import assert from 'node:assert/strict';
import { mkdirSync, mkdtempSync, readFileSync, realpathSync, rmSync, symlinkSync } from 'node:fs';
import { tmpdir } from 'node:os';
import { join } from 'node:path';
import { after, test } from 'node:test';

import { configuredDirRefusal, wallOptions } from '../../src/wall.js';

// Outside the driver's own directory, which the wall protects (its programs).
const scratch = realpathSync(mkdtempSync(join(tmpdir(), 'wall-link-unit-')));
after(() => { rmSync(scratch, { recursive: true, force: true }); });
// A walled AI's own temporary directory (its TMPDIR, which the server names): the wall starts with no other.
const kTmp = join(scratch, 'tmp');
mkdirSync(kTmp);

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
        wallOptions(account, home, cwd, () => undefined, 1, { PATH: '/usr/bin:/bin', TMPDIR: kTmp }, { hook: true }, true, [], writeDirs, readDirs);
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
    assert.match(configuredDirRefusal(join(emma, 'shared'), home, { NEXUS_AI_WRITERS: `/x:${emma}` }) ?? '',
        new RegExp(`inside ${emma}`));
    if (process.platform === 'darwin') {
        assert.ok(configuredDirRefusal(join(emma, 'shared'), home, { NEXUS_AI_WRITERS: emma.toUpperCase() }) !== undefined);
    }
    assert.equal(configuredDirRefusal(join(emma, 'shared'), home, { NEXUS_AI_WRITERS: join(scratch, 'elsewhere') }), undefined);
    const account = { name: 'a', dir: join(home, '.nexus/server/accounts/a'), configDir: join(home, '.nexus/server/harness/claude/a'),
        token: 'not-a-token' };
    const cwd = join(scratch, 'work2', 'review');
    mkdirSync(cwd, { recursive: true });
    assert.throws(() => wallOptions(account, home, cwd, () => undefined, 1, { PATH: '/usr/bin:/bin', TMPDIR: kTmp, NEXUS_AI_WRITERS: emma },
        { hook: true }, true, [], [], [join(emma, 'shared')]), /inside/);
    assert.throws(() => wallOptions(account, home, cwd, () => undefined, 1, { PATH: '/usr/bin:/bin', TMPDIR: kTmp },
        { hook: true }, true, [], [join(home, '.gnupg')], []), /which no AI's wall reaches/);
});

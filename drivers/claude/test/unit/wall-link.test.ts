// An AI's configured directories (ais.json writable_dirs and readable_dirs, the driver's --write-dir and --read-dir):
// the server checked each by its name, and a link put in its place since (by whoever writes its parent) would make the
// wall grant the link's target. Each is granted only as its own real path; a link, or one in its path, is refused.
// Real directories and real links in a scratch directory of the test's own.
import assert from 'node:assert/strict';
import { mkdirSync, mkdtempSync, realpathSync, rmSync, symlinkSync } from 'node:fs';
import { tmpdir } from 'node:os';
import { join } from 'node:path';
import { after, test } from 'node:test';

import { wallOptions } from '../../src/wall.js';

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
        wallOptions(account, home, cwd, () => undefined, 1, { PATH: '/usr/bin:/bin' }, { hook: true }, true, [], writeDirs, readDirs);
    for (const bad of [join(links, 'docs'), join(links, 'other'), join(links, 'other', 'sub'), join(links, 'above', 'shared')]) {
        assert.throws(() => start([bad], []), /not its own real path/, `--write-dir ${bad}`);
        assert.throws(() => start([], [bad]), /not its own real path/, `--read-dir ${bad}`);
    }
    const o = start([plain], [join(other, 'sub')]);
    assert.ok(o.sandbox.filesystem?.allowWrite?.includes(plain), 'a plain directory is written');
});

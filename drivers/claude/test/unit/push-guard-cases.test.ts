// The shared push guard cases (tests/driver/push_guard_cases.json), answered by the Claude driver for Claude: with the
// launcher's core.hooksPath in its environment, Claude's commands, walled or admin, run the guard, and a walled one reads
// the guard's directory. drivers/rpc/test_push_guard_cases.py answers the same cases for the other harnesses.
import assert from 'node:assert/strict';
import { mkdirSync, mkdtempSync, readFileSync, realpathSync, rmSync } from 'node:fs';
import { join, resolve } from 'node:path';
import { after, test } from 'node:test';

import { withoutCredentials } from '../../src/env.js';
import { hardenedGitEnv, pushGuardOf, wallOptions } from '../../src/wall.js';

const scratch = mkdtempSync(join(process.cwd(), '.guard-unit-'));
after(() => { rmSync(scratch, { recursive: true, force: true }); });

const corpus = JSON.parse(readFileSync(resolve(process.cwd(), '../../tests/driver/push_guard_cases.json'), 'utf8')) as
    { harnesses: Record<string, Record<string, string>> };

const launcher = (hooks: string): Record<string, string> => ({ GIT_CONFIG_COUNT: '2', GIT_CONFIG_KEY_0: 'url.x.insteadOf',
    GIT_CONFIG_VALUE_0: 'y', GIT_CONFIG_KEY_1: 'core.hooksPath', GIT_CONFIG_VALUE_1: hooks });

function pairs(env: Record<string, string>): string[][] {
    return Array.from({ length: Number(env['GIT_CONFIG_COUNT']) },
        (_, i) => [env[`GIT_CONFIG_KEY_${String(i)}`] ?? '', env[`GIT_CONFIG_VALUE_${String(i)}`] ?? '']);
}

void test('claude is in the push guard corpus with both modes', () => {
    assert.deepEqual(Object.keys(corpus.harnesses['claude'] ?? {}).sort(), ['admin', 'walled']);
});

void test('the guard the launcher gave is found, the last one named, absolute only', () => {
    assert.equal(pushGuardOf(launcher('/guard/git-hooks')), '/guard');
    assert.equal(pushGuardOf({}), undefined);
    assert.equal(pushGuardOf(launcher('git-hooks')), undefined);
    assert.equal(pushGuardOf({ GIT_CONFIG_COUNT: 'x' }), undefined);
    assert.equal(pushGuardOf({ ...launcher('/a/git-hooks'), GIT_CONFIG_COUNT: '3', GIT_CONFIG_KEY_2: 'core.hooksPath',
        GIT_CONFIG_VALUE_2: '/b/git-hooks' }), '/b');
});

void test('claude walled and admin: the guard is in the environment of its commands, and the walled one reads its directory', () => {
    const home = realpathSync(mkdtempSync(join(scratch, 'home-')));
    const guard = join(home, '.nexus/server/push-guard');
    mkdirSync(join(guard, 'git-hooks'), { recursive: true });
    mkdirSync(join(home, '.nexus/server/harness/claude/a'), { recursive: true });
    const account = { name: 'a', dir: join(home, '.nexus/server/accounts/a'), configDir: join(home, '.nexus/server/harness/claude/a'),
        token: 'not-a-token' };
    // Admin: the environment as the driver has it. Walled: through the hardening and the credential scrub.
    const env = launcher(join(guard, 'git-hooks'));
    assert.deepEqual(pairs(env)[1], ['core.hooksPath', join(guard, 'git-hooks')]);
    const walledEnv = withoutCredentials(hardenedGitEnv(env)).env;
    assert.ok(pairs(walledEnv).some(([k, v]) => k === 'core.hooksPath' && v === join(guard, 'git-hooks')));
    for (const limited of [false, true]) {
        const cwd = limited ? mkdtempSync(join(scratch, 'work-')) : home;
        const o = wallOptions(account, home, cwd, () => undefined, 1,
            { ...env, NEXUS_WALL_READ: '', NEXUS_WALL_WRITE: '', PATH: '/usr/bin:/bin', TMPDIR: mkdtempSync(join(scratch, 'tmp-')) }, { hook: true }, limited);
        const read = o.sandbox.filesystem?.allowRead ?? [];
        if (limited) assert.ok(read.includes(guard), `limited: reads ${guard}: ${JSON.stringify(read)}`);
        // Never written, by the sandbox or the file tools: ~/.nexus is denied whole.
        assert.ok(o.sandbox.filesystem?.denyWrite?.includes(realpathSync(join(home, '.nexus'))));
    }
});

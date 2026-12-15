// The shared git identity cases (tests/driver/git_identity_cases.json), answered by the Claude driver for Claude: with
// the launcher's GIT_AUTHOR_* and GIT_COMMITTER_* in its environment, Claude's commands, walled or admin, commit under
// the AI's own identity. drivers/rpc/test_git_identity_cases.py answers the same cases for the other harnesses.
import assert from 'node:assert/strict';
import { readFileSync } from 'node:fs';
import { resolve } from 'node:path';
import { test } from 'node:test';

import type { Account } from '../../src/account.js';
import { cacheEnv, harnessEnv, scrub, withoutCredentials } from '../../src/env.js';
import { hardenedGitEnv } from '../../src/wall.js';

const corpus = JSON.parse(readFileSync(resolve(process.cwd(), '../../tests/driver/git_identity_cases.json'), 'utf8')) as
    { harnesses: Record<string, Record<string, string>> };

const identity: Record<string, string> = { GIT_AUTHOR_NAME: 'Review', GIT_AUTHOR_EMAIL: 'review@robotgamedevelopers.ai',
    GIT_COMMITTER_NAME: 'Review', GIT_COMMITTER_EMAIL: 'review@robotgamedevelopers.ai' };

const account: Account = { name: 'a', dir: '/h/.nexus/server/accounts/a', configDir: '/h/.nexus/server/harness/claude/a',
    token: 'not-a-token' };

function identityOf(env: Readonly<Record<string, string>>): Record<string, string> {
    return Object.fromEntries(Object.keys(identity).filter(k => k in env).map(k => [k, env[k] ?? '']));
}

void test('claude is in the git identity corpus with both modes', () => {
    assert.deepEqual(Object.keys(corpus.harnesses['claude'] ?? {}).sort(), ['admin', 'walled']);
});

void test('claude admin: the launcher\'s identity reaches Claude\'s environment whole', () => {
    const env = harnessEnv(scrub({ ...identity, PATH: '/usr/bin:/bin' }).env, account);
    assert.deepEqual(identityOf(env), identity);
});

void test('claude walled: the identity passes the git hardening, the caches and the credential scrub', () => {
    // As main.ts builds a walled AI's environment, in the same order.
    const launcher = { ...identity, PATH: '/usr/bin:/bin', GH_TOKEN: 'a-credential' };
    const kept = withoutCredentials(cacheEnv(hardenedGitEnv(scrub(launcher).env), '/tmp/ai'));
    assert.ok(kept.removed.includes('GH_TOKEN'), 'the scrub ran');
    assert.deepEqual(kept.removed.filter(n => n in identity), []);
    assert.deepEqual(identityOf(harnessEnv(kept.env, account)), identity);
});

// The shared no-keychain cases (tests/driver/no_keychain_cases.json), answered by the Claude driver for Claude: the
// environment Claude and every command it runs get names an empty credential.helper as the last helper, after the git
// settings the launcher gave, and turns every prompt off, walled (through the git hardening and the credential scrub) or
// admin, so no git an AI runs reaches the person's osxkeychain (Glenn, 2026-12-17). drivers/rpc/test_no_keychain_cases.py
// answers the same cases for the other harnesses, policy/test_no_keychain.py for the launcher.
import assert from 'node:assert/strict';
import { readFileSync } from 'node:fs';
import { resolve } from 'node:path';
import { test } from 'node:test';

import { kNoPromptEnv, noKeychainGitEnv, withoutCredentials } from '../../src/env.js';
import { hardenedGitEnv } from '../../src/wall.js';

interface Case { name: string; given: Record<string, string>; pairs?: string[][]; kept?: Record<string, string>; refused?: boolean }
const corpus = JSON.parse(readFileSync(resolve(process.cwd(), '../../tests/driver/no_keychain_cases.json'), 'utf8')) as
    { no_prompt: Record<string, string>; harnesses: Record<string, Record<string, string>>; cases: Case[] };

function pairs(env: Record<string, string>): string[][] {
    return Array.from({ length: Number(env['GIT_CONFIG_COUNT']) }, (_, i) => {
        const key = env[`GIT_CONFIG_KEY_${String(i)}`];
        const value = env[`GIT_CONFIG_VALUE_${String(i)}`];
        assert.ok(key !== undefined && value !== undefined, `pair ${String(i)} is named by the count`);
        return [key, value];
    });
}

function assertNoKeychain(env: Record<string, string>, why: string): void {
    const helpers = pairs(env).filter(([key]) => key === 'credential.helper').map(([, value]) => value);
    assert.ok(helpers.length > 0, `${why}: no credential.helper pair`);
    assert.equal(helpers[helpers.length - 1], '', why);
    for (const [name, value] of Object.entries(corpus.no_prompt)) assert.equal(env[name], value, `${why}: ${name}`);
}

const launcher = { GIT_CONFIG_COUNT: '2', GIT_CONFIG_KEY_0: 'url.x.insteadOf', GIT_CONFIG_VALUE_0: 'y',
    GIT_CONFIG_KEY_1: 'core.hooksPath', GIT_CONFIG_VALUE_1: '/guard/git-hooks' };

void test('the driver says what the corpus says, and claude is in it', () => {
    assert.deepEqual({ ...kNoPromptEnv }, corpus.no_prompt);
    assert.ok(corpus.harnesses['claude']);
});

void test('every case of the corpus', () => {
    for (const c of corpus.cases) {
        if (c.refused === true) {
            assert.throws(() => noKeychainGitEnv(c.given), /Invalid Git config count/, c.name);
            continue;
        }
        const env = noKeychainGitEnv(c.given);
        assert.deepEqual(pairs(env), c.pairs, c.name);
        assertNoKeychain(env, c.name);
        for (const [name, value] of Object.entries(c.kept ?? {})) assert.equal(env[name], value, c.name);
        // Applied again (the launcher, then the driver): nothing more.
        assert.deepEqual(noKeychainGitEnv(env), env, c.name);
    }
});

void test('claude admin and walled: the launcher\'s settings kept, then no keychain, through the hardening and the scrub', () => {
    const given: Record<string, string>[] = [launcher, {}];
    for (const env of given) {
        // Admin: the driver's environment as main.ts startHarness gives it to Claude.
        const admin = noKeychainGitEnv(env);
        assertNoKeychain(admin, 'admin');
        // Walled: then the git hardening and the credential scrub, which must keep every pair and the prompts off.
        const walled = withoutCredentials(hardenedGitEnv(admin)).env;
        assertNoKeychain(walled, 'walled');
        if (env === launcher) {
            assert.deepEqual(pairs(walled).slice(0, 3), [...pairs(launcher), ['credential.helper', '']]);
        }
    }
});

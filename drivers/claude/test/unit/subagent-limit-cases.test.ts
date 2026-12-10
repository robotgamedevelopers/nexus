// The shared sub-agent limit cases (tests/driver/subagent_limit_cases.json), answered by the Claude driver for Claude:
// the server's --max-subagents is parsed, refused out of range, and reaches the environment Claude is started with as
// CLAUDE_CODE_MAX_CONCURRENT_SUBAGENTS. drivers/rpc/test_subagent_limit_cases.py answers the same cases for Codex,
// Grok, Antigravity and Muse. No harness is started and nothing is reached: the environment is built as main.ts builds
// it, from an argument list as the server gives it.

import assert from 'node:assert/strict';
import {readFileSync} from 'node:fs';
import {test} from 'node:test';

import {Driver, parseArguments} from '../../src/driver.js';
import {harnessEnv} from '../../src/env.js';
import {kClaudeSubagentVariable, kDefaultMaxSubagents, parseMaxSubagents, withSubagentLimit} from '../../src/subagents.js';
import {settle, TestHost} from './host.js';

interface Case {name: string; harness: string; max_subagents: number; knob: string | null; env: Record<string, string>; args: string[]}

// From dist/test/unit to the repository's root.
const kCorpus = JSON.parse(readFileSync(new URL('../../../../../tests/driver/subagent_limit_cases.json', import.meta.url), 'utf8')) as
    {default: number; cases: Case[]};
// The harnesses drivers/rpc answers; every other harness of a case is this driver's.
const kAnsweredElsewhere = new Set(['codex', 'grok', 'muse', 'antigravity']);

void test('every harness has a case, and every case a driver', () => {
    const harnesses = new Set(kCorpus.cases.map((c) => c.harness));
    assert.deepEqual([...harnesses].sort(), [...kAnsweredElsewhere, 'claude'].sort());
    assert.equal(kCorpus.default, kDefaultMaxSubagents);
});

void test('the driver hands each Claude case to Claude in its environment', () => {
    const mine = kCorpus.cases.filter((c) => !kAnsweredElsewhere.has(c.harness));
    assert.ok(mine.length > 0, 'no claude case in tests/driver/subagent_limit_cases.json');
    for (const c of mine) {
        assert.equal(c.knob, kClaudeSubagentVariable, c.name);
        assert.deepEqual(c.args, [], c.name);
        const parsed = parseArguments(['--account', 'work', '--cwd', '/w', '--max-subagents', String(c.max_subagents)]);
        assert.ok(!('error' in parsed), c.name);
        if ('error' in parsed) continue;
        assert.equal(parsed.maxSubagents, c.max_subagents, c.name);
        // As main.ts builds it: the scrubbed environment, the account's directory, and the limit.
        const env = withSubagentLimit(harnessEnv({PATH: '/usr/bin'}, {configDir: '/c'} as Parameters<typeof harnessEnv>[1]),
            parsed.maxSubagents ?? kDefaultMaxSubagents);
        for (const [name, value] of Object.entries(c.env)) assert.equal(env[name], value, c.name);
    }
});

void test('a value from the server out of range is refused, and none is the default', () => {
    for (const bad of ['0', '1025', '-1', '2.5', '', 'x', '99999'])
        assert.ok('error' in parseArguments(['--account', 'work', '--cwd', '/w', '--max-subagents', bad]), bad);
    assert.ok('error' in parseArguments(['--account', 'work', '--cwd', '/w', '--max-subagents', '3', '--max-subagents', '4']));
    const none = parseArguments(['--account', 'work', '--cwd', '/w']);
    assert.ok(!('error' in none) && none.maxSubagents === undefined);
    assert.equal(parseMaxSubagents('1024'), 1024);
    assert.equal(parseMaxSubagents('1'), 1);
});

void test('the driver starts Claude with the server\'s value, and the default with none', async () => {
    for (const [given, want] of [[7, 7], [undefined, kDefaultMaxSubagents]] as const) {
        const host = new TestHost();
        const driver = new Driver(host, { account: 'main', cwd: '/work', resume: 'abc-123', settingSources: [],
            ...(given === undefined ? {} : {maxSubagents: given}) });
        driver.start();
        await settle();
        assert.equal(host.harness.start.maxSubagents, want);
    }
});

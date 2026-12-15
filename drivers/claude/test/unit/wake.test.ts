import assert from 'node:assert/strict';
import { readFileSync } from 'node:fs';
import { test } from 'node:test';

import { wakePrompt } from '../../src/wake.js';

interface Case { results: string[]; commands?: number; prompt: string }

void test('wake summaries match the shared corpus, including mixed agent and command results', () => {
    const file = new URL('../../../../../tests/driver/wake_cases.json', import.meta.url);
    const { cases } = JSON.parse(readFileSync(file, 'utf8')) as { cases: Case[] };
    assert.ok(cases.length > 0);
    for (const c of cases) assert.equal(wakePrompt(c.results, c.commands ?? 0), c.prompt);
});

void test('count every result but show only the first 16, shortening at a sentence', () => {
    const results = ['Done. ' + 'x'.repeat(400), ...Array.from({ length: 16 }, (_, i) => String(i))];
    const lines = wakePrompt(results, 0).split('\n');
    assert.equal(lines.length, 17);
    assert.equal(lines[0], '17 sub-agents finished:');
    assert.equal(lines[1], '- Done. …');
    assert.equal(lines.at(-1), '- 14');
});

import assert from 'node:assert/strict';
import { readFileSync } from 'node:fs';
import { test } from 'node:test';

import { wakePrompt } from '../../src/wake.js';

interface Case { results: string[]; commands?: number; prompt: string }

interface Cut { prefix: string; unit: string; count: number; tail?: string; kept: number; suffix: string }

void test('wake summaries match the shared corpus, including mixed agent and command results', () => {
    const file = new URL('../../../../../tests/driver/wake_cases.json', import.meta.url);
    const { cases, cuts } = JSON.parse(readFileSync(file, 'utf8')) as { cases: Case[]; cuts: Cut[] };
    assert.ok(cases.length > 0);
    for (const c of cases) assert.equal(wakePrompt(c.results, c.commands ?? 0), c.prompt);
    assert.ok(cuts.length > 0);
    for (const c of cuts) {
        const text = c.prefix + c.unit.repeat(c.count) + (c.tail ?? '');
        const shown = Array.from(text).slice(0, c.kept).join('') + c.suffix;
        assert.equal(wakePrompt([text], 0), '1 sub-agent finished:\n- ' + shown);
    }
});

void test('count every result but show only the first 16, shortening at a sentence', () => {
    const results = ['Done. ' + 'x'.repeat(400), ...Array.from({ length: 16 }, (_, i) => String(i))];
    const lines = wakePrompt(results, 0).split('\n');
    assert.equal(lines.length, 17);
    assert.equal(lines[0], '17 sub-agents finished:');
    assert.equal(lines[1], '- Done. …');
    assert.equal(lines.at(-1), '- 14');
});

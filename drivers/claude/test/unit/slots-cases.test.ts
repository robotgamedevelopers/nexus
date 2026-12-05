// The shared sub-agent capacity cases (tests/driver/slots_cases.json), answered by the Claude driver for Claude:
// runningReadout says how many run, who holds them and the background programs, in the words every harness uses.
// drivers/rpc/test_slots_cases.py answers the same cases for Codex, Grok, Antigravity and Muse. No time, no harness.

import assert from 'node:assert/strict';
import {readFileSync} from 'node:fs';
import {test} from 'node:test';

import {runningReadout} from '../../src/slots.js';

interface Case {name: string; harness: string; labels?: string[]; programs?: number; max_subagents?: number; readout: string}

// From dist/test/unit to the repository's root.
const kCorpus = JSON.parse(readFileSync(new URL('../../../../../tests/driver/slots_cases.json', import.meta.url), 'utf8')) as {cases: Case[]};

void test('the corpus has Claude cases, and the driver answers each one', () => {
    const mine = kCorpus.cases.filter((c) => c.harness === 'claude');
    assert.ok(mine.length > 0, 'no claude case in tests/driver/slots_cases.json');
    for (const c of mine) assert.equal(runningReadout(c.harness, c.labels ?? [], c.programs ?? 0, c.max_subagents), c.readout, c.name);
});

void test('every harness with no slot count is read out in the same words', () => {
    for (const c of kCorpus.cases.filter((k) => k.harness !== 'muse'))
        assert.equal(runningReadout(c.harness, c.labels ?? [], c.programs ?? 0, c.max_subagents), c.readout, c.name);
});

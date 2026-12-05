// The project's AGENTS.md reaches every harness (tests/driver/agents_md_cases.json), as the Claude driver gives it to
// Claude: the launcher's startup context, with the block in it, becomes the system prompt's append of every query,
// fresh or resumed. drivers/rpc/test_agents_md_cases.py answers the same cases for Codex, Antigravity, Grok and Muse.
// The harness is a fake: no real time, no server, no network.

import assert from 'node:assert/strict';
import {readFileSync} from 'node:fs';
import {test} from 'node:test';

import {Driver} from '../../src/driver.js';
import {settle, TestHost} from './host.js';

interface Case {harness: string; how: string; new: boolean; resumed: boolean}

// From dist/test/unit to the repository's root.
const kCorpus = JSON.parse(readFileSync(new URL('../../../../../tests/driver/agents_md_cases.json', import.meta.url), 'utf8')) as
    {block: {begin: string; end: string; rule: string}; cases: Case[]};
// The rpc driver's harnesses, which drivers/rpc/test_agents_md_cases.py answers; the rest of the corpus is this driver's.
const kAnsweredElsewhere = new Set(['codex', 'antigravity', 'grok', 'muse']);

void test('every case of the corpus has a driver that answers it', () => {
    const harnesses = kCorpus.cases.map((c) => c.harness);
    assert.equal(new Set(harnesses).size, harnesses.length);
    assert.ok(harnesses.includes('claude'), 'no claude case in tests/driver/agents_md_cases.json');
    for (const harness of harnesses)
        assert.ok(harness === 'claude' || kAnsweredElsewhere.has(harness), `${harness}: no driver test answers this harness`);
});

void test('the block rides the startup context of a fresh and a resumed Claude session, once, and the query appends it', async () => {
    const claude = kCorpus.cases.find((c) => c.harness === 'claude');
    assert.ok(claude?.new && claude.resumed, 'Claude takes the block in a new and in a resumed session');
    const {begin, end, rule} = kCorpus.block;
    const block = `${begin}\nThe project's rules, from /p/AGENTS.md:\n\n${rule}\n${end}\n`;
    for (const resume of [undefined, 'existing']) {
        const host = new TestHost();
        const driver = new Driver(host, {account: 'main', cwd: '/work', settingSources: [],
            startupContext: `standing instructions\n\n${block}`, ...(resume === undefined ? {} : {resume})});
        driver.start();
        await settle();
        const context = host.harness.start.startupContext ?? '';
        assert.equal(context.split(begin).length - 1, 1, String(resume));
        assert.equal(context.split(end).length - 1, 1, String(resume));
        assert.ok(context.includes(rule), String(resume));
    }
    // The harness gets the whole startup context as the system prompt's append, whatever else it carries (main.ts).
    const main = readFileSync(new URL('../../../src/main.ts', import.meta.url), 'utf8');
    assert.match(main, /systemPrompt: \{ type: 'preset', preset: 'claude_code', append: startupContext \}/);
});

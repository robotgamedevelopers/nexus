// The shared out-of-credits cases (tests/driver/quota_cases.json), answered by the Claude driver: Claude's refusal is
// the template every harness follows (Glenn, 2026-12-02: "Claude is already perfect. don't break it. that's the
// template"). Each case ends its turn with one usage-limit error carrying the reset time Claude named, done outcome
// error, and no text of the refusal in the transcript. drivers/rpc/test_quota_cases.py answers the same cases for Codex,
// Antigravity, Grok and Muse. The harness is a fake and the time now is the corpus's.

import assert from 'node:assert/strict';
import {readFileSync} from 'node:fs';
import {test} from 'node:test';

import {assistant, init, rateLimit, result} from '../fake-harness.js';
import {line, settle, started} from './host.js';

interface Case {name: string; harness: string; form: 'reply' | 'error'; said?: string; resets_at: number | null}
interface Corpus {now: number; cases: Case[]}

// From dist/test/unit to the repository's root.
const kCorpus = JSON.parse(readFileSync(new URL('../../../../../tests/driver/quota_cases.json', import.meta.url), 'utf8')) as Corpus;
const S = 'session-1';

void test('the corpus has a Claude case, and every Claude case is its refusal said in words', () => {
    const mine = kCorpus.cases.filter((c) => c.harness === 'claude');
    assert.ok(mine.length > 0, 'no claude case in tests/driver/quota_cases.json');
    for (const c of mine) assert.equal(c.form, 'reply', c.name);
});

void test('each Claude refusal is one usage limit with its reset time and no text', async () => {
    for (const c of kCorpus.cases.filter((k) => k.harness === 'claude')) {
        const said = c.said ?? '';
        const { host, driver } = await started();
        host.nowMs = kCorpus.now * 1000;
        driver.feed(line({ kind: 'send', turn: 1, prompt: 'continue' }));
        await settle();
        host.harness.emit(init(S), assistant(S, 'm1', [{ type: 'text', text: said }], 'rate_limit'),
            result(S, { isError: true, result: said, cost: 0 }));
        await settle();
        const out = host.take();
        assert.deepEqual(out.map((m) => m.kind), ['error', 'done'], c.name);
        const e = out[0] as { code?: string; resets_at?: number };
        assert.equal(e.code, 'usage-limit', c.name);
        assert.equal(e.resets_at, c.resets_at ?? undefined, c.name);
        assert.equal((out[1] as { outcome?: string }).outcome, 'error', c.name);
    }
});

void test('live percentages match the other drivers, including half points and overages', async () => {
    const cases = JSON.parse(readFileSync(new URL('../../../../../tests/driver/quota_reporting_cases.json', import.meta.url),
        'utf8')) as Array<{ percent: number; reported: number | null }>;
    const { host, driver } = await started();
    driver.feed(line({ kind: 'send', turn: 1, prompt: 'continue' }));
    await settle();
    host.harness.emit(init(S));
    for (const c of cases) {
        host.harness.emit(rateLimit(S, { rateLimitType: 'five_hour', utilization: c.percent / 100 }));
        await settle();
        assert.deepEqual(host.take().filter((m) => m.kind === 'quota'), c.reported === null ? [] :
            [{ kind: 'quota', minutes: 300, used_percent: c.reported }], String(c.percent));
    }
});

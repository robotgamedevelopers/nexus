// The shared status cases (tests/driver/status_cases.json), answered by the Claude driver; drivers/rpc/test_status_cases.py
// answers the same cases for Codex, Antigravity, Grok and Muse. Every harness says what its AI is doing in one
// vocabulary (docs/driver-protocol.md `status`; Glenn, 2026-12-05: "Let's learn what we can from rex and incorporate
// its good ideas"): working when a turn opens, done when it ends well, blocked on auth, credits or an error in Claude's
// own words, never a cause the driver made up. Written only to a server whose server line named "status". The harness
// is a fake and the time now is the corpus's.

import assert from 'node:assert/strict';
import {readFileSync} from 'node:fs';
import {test} from 'node:test';

import type { DriverMessage } from '../../src/protocol.js';
import { StatusVoice, oneLine, kMaxStatusMsg } from '../../src/status.js';
import {assistant, init, result} from '../fake-harness.js';
import {line, settle, started} from './host.js';

interface Case {
    harness: string; event: string; said?: string; statuses: Record<string, unknown>[]; msg_has?: string;
}
interface Corpus {now: number; events: string[]; cases: Case[]}

// From dist/test/unit to the repository's root.
const kCorpus = JSON.parse(readFileSync(new URL('../../../../../tests/driver/status_cases.json', import.meta.url), 'utf8')) as Corpus;
const S = 'session-1';
type Status = Extract<DriverMessage, { kind: 'status' }>;

void test('the corpus has every event for Claude', () => {
    const mine = kCorpus.cases.filter((c) => c.harness === 'claude').map((c) => c.event).sort();
    assert.deepEqual(mine, [...kCorpus.events].sort());
});

void test('each Claude case says its statuses', async () => {
    for (const c of kCorpus.cases.filter((k) => k.harness === 'claude')) {
        const { host, driver } = await started();
        host.nowMs = kCorpus.now * 1000;
        host.timeZone = 'Europe/London';
        driver.feed(line({ kind: 'server', features: ['status'] }));
        driver.feed(line({ kind: 'send', turn: 1, prompt: 'continue' }));
        await settle();
        const said = c.said ?? '';
        if (c.event === 'reply') {
            host.harness.emit(init(S), assistant(S, 'm1', [{ type: 'text', text: 'All green.' }]), result(S));
        } else {
            const code = c.event === 'usage-limit' ? 'rate_limit' : c.event === 'signed-out' ? 'authentication_failed'
                : 'server_error';
            host.harness.emit(init(S), assistant(S, 'm1', [{ type: 'text', text: said }], code),
                result(S, { isError: true, result: said, cost: 0 }));
        }
        await settle();
        const out = host.take();
        const statuses = out.filter((m): m is Status => m.kind === 'status');
        assert.equal(out[0]?.kind, 'status', `${c.event}: working before anything of the turn`);
        assert.deepEqual(statuses.map((m) => Object.fromEntries(Object.entries(m).filter(([k]) => k !== 'kind' && k !== 'msg'))), c.statuses, c.event);
        const last = statuses[statuses.length - 1];
        if (c.msg_has !== undefined) assert.ok(last?.msg?.includes(c.msg_has), `${c.event}: ${JSON.stringify(last)}`);
        if (last?.state === 'blocked') {
            const errors = out.filter((m): m is Extract<DriverMessage, { kind: 'error' }> => m.kind === 'error');
            assert.equal(last.msg, oneLine(errors[errors.length - 1]?.cause ?? ''), c.event);
        }
    }
});

void test('no status line without the server feature', async () => {
    const { host, driver } = await started();
    driver.feed(line({ kind: 'send', turn: 1, prompt: 'continue' }));
    await settle();
    host.harness.emit(init(S), result(S));
    await settle();
    assert.deepEqual(host.take().filter((m) => m.kind === 'status'), []);
});

void test('the voice alone: the same rules as drivers/rpc/nexus_rpc/status.py', () => {
    const v = new StatusVoice();
    assert.deepEqual(v.opened(), [{ kind: 'status', state: 'working' }]);
    assert.deepEqual(v.wrote({ kind: 'error', code: 'session-not-found', cause: 'x', fix: 'y', turn: 1 }), []);
    assert.deepEqual(v.wrote({ kind: 'error', code: 'harness', cause: 'two\nlines', fix: 'y', turn: 1 }), []);
    assert.deepEqual(v.wrote({ kind: 'done', turn: 1, outcome: 'error' }),
        [{ kind: 'status', state: 'blocked', blocked_on: 'error', msg: 'two lines' }]);
    assert.deepEqual(v.opened(), [{ kind: 'status', state: 'working' }]);
    assert.deepEqual(v.wrote({ kind: 'done', turn: 2, outcome: 'stopped' }), [{ kind: 'status', state: 'idle' }]);
    assert.deepEqual(v.wrote({ kind: 'busy', busy: true }), [{ kind: 'status', state: 'working' }]);
    assert.deepEqual(v.wrote({ kind: 'busy', busy: false }), [{ kind: 'status', state: 'idle' }]);
    v.opened();
    assert.deepEqual(v.wrote({ kind: 'done', turn: 3, outcome: 'ok' }), [{ kind: 'status', state: 'done' }]);
    assert.deepEqual(v.wrote({ kind: 'busy', busy: false }), []);
    assert.deepEqual(v.wrote({ kind: 'error', code: 'no-credential', cause: 'Signed out.', fix: 'y' }),
        [{ kind: 'status', state: 'blocked', blocked_on: 'auth', msg: 'Signed out.' }]);
    v.opened();
    v.wrote({ kind: 'error', code: 'usage-limit', cause: 'limit', fix: 'y', turn: 4, resets_at: 7 });
    assert.deepEqual(v.wrote({ kind: 'done', turn: 4, outcome: 'error' }),
        [{ kind: 'status', state: 'blocked', blocked_on: 'credits', msg: 'limit', resets_at: 7 }]);
    assert.ok(new TextEncoder().encode(oneLine('é'.repeat(400))).length <= kMaxStatusMsg);
});

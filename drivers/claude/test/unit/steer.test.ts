// Messages written into a turn that runs (docs/driver-protocol.md, "Steering a turn"), against Claude Code 2.1.322 as
// it was recorded through the SDK (test/fixtures/claude-2.1.322-steer-*.jsonl, -interrupt-agent.jsonl): no process,
// no clock, no network. The recordings: the main agent starts a background agent (a Bash `sleep 20` twice), then
//   steer-fold      a foreground `sleep 6`; 1 s into it a user message is pushed with a uuid. Claude says it queued
//                   it (command_lifecycle queued), folds it into the running turn at the tool boundary ("The user sent
//                   a new message while you were working"), says started and completed, and stamps the turn's next
//                   request, reply and result with its uuid; the agent runs on and finishes 34 s after the turn.
//   steer-boundary  its last model call (no tool) is slow; 1 s into it the message is pushed. The turn's result comes
//                   first, and Claude runs the message as its own run 2 ms later (init, requesting, the reply, a second
//                   result, each with the uuid); the agent runs on.
//   interrupt-agent as steer-fold, but the recorder interrupts the turn instead: Claude stops the background agent
//                   (task_notification stopped) 11 ms after the interrupt, before the turn's result.

import assert from 'node:assert/strict';
import { readFileSync } from 'node:fs';
import { join } from 'node:path';
import { test } from 'node:test';

import type { SDKMessage } from '@anthropic-ai/claude-agent-sdk';

import type { DriverMessage } from '../../src/protocol.js';
import { result } from '../fake-harness.js';
import { line, settle, started } from './host.js';

const S = 'session-1';
const kFixtures = join(import.meta.dirname, '..', '..', '..', 'test', 'fixtures');
const kSteer = 'STEER-MSG read the queued prompts now';

/** A recording, its session id the test's, and every uuid it pushed replaced by `uuid`. */
function recording(name: string, uuid = ''): SDKMessage[] {
    const text = readFileSync(join(kFixtures, `claude-2.1.322-${name}.jsonl`), 'utf8').trim();
    const pushed = /"command_uuid":"([0-9a-f-]{36})"/.exec(text)?.[1];
    const all = pushed === undefined || uuid === '' ? text : text.split(pushed).join(uuid);
    return all.split('\n').map((l) => ({ ...JSON.parse(l) as object, session_id: S }) as SDKMessage);
}

/** The index just after the first message `pred` holds for. */
function after(rec: SDKMessage[], pred: (m: SDKMessage) => boolean): number {
    const i = rec.findIndex(pred);
    assert.ok(i >= 0);
    return i + 1;
}

const isForegroundSleep = (m: SDKMessage): boolean => m.type === 'assistant' && m.parent_tool_use_id === null
    && m.message.content.some((b) => b.type === 'tool_use' && (b.input as { command?: string }).command === 'sleep 6');
const isResult = (m: SDKMessage): boolean => m.type === 'result';

/** What the server reads, in a form a test compares: the queue's ids, text, a count, the end. A child-agents line
 * that only tells a model (/agents: the agent's own first message names the model it runs) repeats the count before
 * it, and is left out. */
function wire(out: DriverMessage[]): string[] {
    let count = -1;
    return out.flatMap((m) => {
        if (m.kind === 'child-agents') {
            const same = m.count === count;
            count = m.count;
            return same ? [] : [`count ${String(m.count)}`];
        }
        return m.kind === 'queue' ? [`queue ${m.steer.join(',')}`] : m.kind === 'text' ? [`text ${m.delta}`]
            : m.kind === 'done' ? [`done ${m.outcome}`] : m.kind === 'wake' ? ['wake'] : [];
    });
}

void test('steer (recorded): a message written into a turn with a background agent folds in at the next tool boundary; nothing is stopped', async () => {
    const { host, driver } = await started();
    driver.feed(line({ kind: 'send', turn: 1, prompt: 'RECORD-MAIN Start an agent in the background.' }));
    await settle();
    // The turn runs: the agent starts, then the foreground sleep.
    const first = recording('steer-fold');
    const sleeping = after(first, isForegroundSleep);
    host.harness.emit(...first.slice(0, sleeping));
    await settle();
    assert.deepEqual(wire(host.take()), ['count 1']);
    // The person's message, written into the turn: pushed into the query at once, with a uuid; Claude has not taken it.
    driver.feed(line({ kind: 'steer', turn: 1, id: 1, text: kSteer }));
    await settle();
    assert.deepEqual(host.harness.prompts, ['RECORD-MAIN Start an agent in the background.', kSteer]);
    const uuid = host.harness.uuids[1] ?? '';
    assert.match(uuid, /^[0-9a-f-]{36}$/);
    assert.deepEqual(wire(host.take()), ['queue 1']);
    // The rest of the turn as recorded, the uuid Claude reports being the driver's.
    const rec = recording('steer-fold', uuid);
    const end = after(rec, isResult);
    host.harness.emit(...rec.slice(sleeping, end));
    await settle();
    assert.deepEqual(wire(host.take()), ['queue ', 'text steer-read', 'done ok']);
    // No stop of any kind went to Claude; the agent still counts, and its end, after the turn, wakes the AI.
    assert.deepEqual(host.harness.calls, []);
    host.harness.emit(...rec.slice(end));
    await settle();
    assert.deepEqual(wire(host.take()), ['count 0', 'wake']);
    assert.equal(host.settledLines, 1);
});

void test('steer (recorded): a message Claude takes only after the turn\'s result runs as a second run of the same turn', async () => {
    const { host, driver } = await started();
    driver.feed(line({ kind: 'send', turn: 1, prompt: 'RECORD-MAIN Start an agent in the background.' }));
    await settle();
    const first = recording('steer-boundary');
    // Pushed during the last model call: after the agent's task_progress, before the "Started." reply.
    const before = after(first, (m) => m.type === 'system' && m.subtype === 'task_progress');
    host.harness.emit(...first.slice(0, before));
    await settle();
    driver.feed(line({ kind: 'steer', turn: 1, id: 1, text: kSteer }));
    await settle();
    const uuid = host.harness.uuids[1] ?? '';
    const rec = recording('steer-boundary', uuid);
    const firstResult = after(rec, isResult);
    host.harness.emit(...rec.slice(before, firstResult));
    await settle();
    // The run's result does not end the turn: Claude runs the message next.
    assert.deepEqual(wire(host.take()), ['count 1', 'queue 1', 'text Started.']);
    const secondResult = firstResult + after(rec.slice(firstResult), isResult);
    host.harness.emit(...rec.slice(firstResult, secondResult));
    await settle();
    assert.deepEqual(wire(host.take()), ['queue ', 'text steer-read', 'done ok']);
    assert.deepEqual(host.harness.calls, []);
    host.harness.emit(...rec.slice(secondResult));
    await settle();
    assert.deepEqual(wire(host.take()), ['count 0', 'wake']);
});

void test('a stop is the one thing that ends the agents: Claude stops a background agent on an interrupt (recorded)', async () => {
    const { host, driver } = await started();
    driver.feed(line({ kind: 'send', turn: 1, prompt: 'RECORD-MAIN Start an agent in the background.' }));
    await settle();
    const rec = recording('interrupt-agent');
    const sleeping = after(rec, isForegroundSleep);
    host.harness.emit(...rec.slice(0, sleeping));
    await settle();
    driver.feed(line({ kind: 'stop', turn: 1 }));
    await settle();
    host.harness.emit(...rec.slice(sleeping));
    await settle();
    assert.deepEqual(host.harness.calls, ['interrupt']);
    assert.deepEqual(wire(host.take()), ['count 1', 'count 0', 'done stopped']);
});

void test('steer: one the query has not read when the turn ends waits again on the server', async () => {
    const { host, driver } = await started();
    host.harness.readLimit = 1;                          // the query reads the turn's prompt and no more input
    driver.feed(line({ kind: 'send', turn: 1, prompt: 'go' }));
    await settle();
    driver.feed(line({ kind: 'steer', turn: 1, id: 1, text: 'one' }));
    await settle();
    host.harness.emit(result(S));
    await settle();
    // Never read: taken back, still in the queue at the done, which the server reads as never taken in.
    assert.deepEqual(wire(host.take()), ['queue 1', 'done ok']);
    host.harness.takePrompts();
    await settle();
    assert.deepEqual(host.harness.prompts, ['go']);
});

void test('steer: a stop with a message Claude read but has not taken in ends the turn; the message is taken, as Claude runs it next', async () => {
    const { host, driver } = await started();
    driver.feed(line({ kind: 'send', turn: 1, prompt: 'go' }));
    await settle();
    driver.feed(line({ kind: 'steer', turn: 1, id: 1, text: 'one' }));
    await settle();
    driver.feed(line({ kind: 'stop', turn: 1 }));
    await settle();
    host.harness.emit(result(S, { subtype: 'error_during_execution', errors: ['interrupted'] }));
    await settle();
    assert.deepEqual(wire(host.take()), ['queue 1', 'queue ', 'done stopped']);
});

void test('steer: lines that cross the turn\'s end are ignored; one for a turn never sent, or an id not above the last, is refused', async () => {
    const { host, driver } = await started();
    driver.feed(line({ kind: 'send', turn: 1, prompt: 'go' }));
    await settle();
    host.harness.emit(result(S));
    await settle();
    host.take();
    driver.feed(line({ kind: 'steer', turn: 1, id: 1, text: 'late' }));
    await settle();
    assert.deepEqual(host.take(), []);
    assert.deepEqual(host.harness.prompts, ['go']);
    driver.feed(line({ kind: 'steer', turn: 1, id: 1, text: 'again' }));
    await settle();
    const out = host.take();
    assert.equal(out[0]?.kind, 'error');
    assert.equal(host.exitCode, 3);
});

void test('steer: written before the turn\'s prompt reached the query, it goes in after the prompt', async () => {
    const { host, driver } = await started();
    host.harness.holdPrompts = true;
    driver.feed(line({ kind: 'send', turn: 1, prompt: 'go' }));
    driver.feed(line({ kind: 'steer', turn: 1, id: 1, text: 'then this' }));
    await settle();
    host.harness.takePrompts();
    await settle();
    assert.deepEqual(host.harness.prompts, ['go', 'then this']);
});

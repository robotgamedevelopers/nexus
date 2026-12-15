// The driver's busy line and its count of background work (docs/driver-protocol.md, busy and child-agents;
// models/ClaudeChildAgents.tla): the server shows the AI grey, stopped and waiting for input, only when no turn is open,
// the count is zero and busy is false, so each of these must hold whenever Claude has work of its own. Most cases run
// recordings of the pinned Claude Code (test/fixtures, made through the SDK against a scripted Messages API with a fake
// HOME and the keychain denied): no process, clock or network here.

import assert from 'node:assert/strict';
import { readFileSync } from 'node:fs';
import { join } from 'node:path';
import { test } from 'node:test';

import type { SDKMessage } from '@anthropic-ai/claude-agent-sdk';

import { Driver, type Host, stoppedNote } from '../../src/driver.js';
import type { DriverMessage } from '../../src/protocol.js';
import { kSubscription, result } from '../fake-harness.js';
import { line, settle, started, TestHost } from './host.js';

const S = 'session-1';
const kFixtures = join(import.meta.dirname, '..', '..', '..', 'test', 'fixtures');

/** A recording, split at its results: what Claude wrote up to and including each turn's result, and what came after. */
function recording(name: string): SDKMessage[][] {
    const all = readFileSync(join(kFixtures, `claude-2.1.322-${name}.jsonl`), 'utf8').trim().split('\n')
        .map((l) => ({ ...JSON.parse(l) as object, session_id: S }) as SDKMessage);
    const parts: SDKMessage[][] = [[]];
    for (const m of all) {
        parts[parts.length - 1]?.push(m);
        if (m.type === 'result') parts.push([]);
    }
    return parts;
}

/** The lines that say what the AI is doing between turns, and the turns' ends, in order. */
function activity(out: DriverMessage[]): string[] {
    return out.flatMap((m) => m.kind === 'busy' ? [`busy ${String(m.busy)}`] : m.kind === 'child-agents' ? [`count ${String(m.count)}`]
        : m.kind === 'done' ? [`done ${String(m.turn)}`] : m.kind === 'wake' ? ['wake'] : []);
}

const base = { type: 'system', uuid: '00000000-0000-0000-0000-000000000000', session_id: S } as const;

void test('busy: a backgrounded shell counts until it ends; Claude\'s turn for it is busy from its end (recorded)', async () => {
    // claude-2.1.322-bgshell.jsonl: turn 1 runs `sleep 8; echo done` with run_in_background (task_started, local_bash,
    // is_backgrounded true) and a quick foreground Bash, and ends; 8 s later the shell's task_notification
    // (completed), and Claude begins a turn of its own 30 ms after it.
    const [turn1 = [], after = []] = recording('bgshell');
    const { host, driver } = await started();
    driver.feed(line({ kind: 'send', turn: 1, prompt: 'Start a shell in the background.' }));
    await settle();
    host.harness.emit(...turn1);
    await settle();
    // The shell outlives the turn: counted, so the AI is not grey after the done.
    assert.deepEqual(activity(host.take()), ['count 1', 'done 1']);
    host.harness.emit(...after);
    await settle();
    // Busy before the count falls to zero, so the server never reads grey in between; not busy once Claude's own
    // turn has ended (its wake waits on the server).
    const out = host.take();
    assert.deepEqual(activity(out), ['busy true', 'count 0', 'wake', 'busy false']);
    assert.deepEqual(out.find((m) => m.kind === 'wake'),
        { kind: 'wake', prompt: '1 background command finished:\n- wait in the background: Background command "wait in the background" completed (exit code 0)' });
});

void test('busy: a background task that ends while the last request runs makes the turn\'s done busy first (recorded)', async () => {
    // claude-2.1.322-race.jsonl: the shell (`sleep 2`) ends while turn 1's last request is still answering, so the
    // request did not carry it; Claude begins a turn of its own 9 ms after the result.
    const [turn1 = [], after = []] = recording('race');
    const { host, driver } = await started();
    driver.feed(line({ kind: 'send', turn: 1, prompt: 'Start a shell in the background.' }));
    await settle();
    host.harness.emit(...turn1);
    await settle();
    assert.deepEqual(activity(host.take()), ['count 1', 'count 0', 'busy true', 'done 1']);
    host.harness.emit(...after);
    await settle();
    assert.deepEqual(activity(host.take()), ['wake', 'busy false']);
});

void test('busy: a background task that ends before the turn\'s next request is carried by it: no busy (recorded)', async () => {
    // claude-2.1.322-inturn.jsonl: the shell (`sleep 2`) ends while a foreground `sleep 5` runs; the next request
    // carries its result, and no turn of Claude's own follows (15 s recorded after the result). The foreground shell
    // is a task too (task_started, is_backgrounded false) and never counts.
    const [turn1 = [], after = []] = recording('inturn');
    assert.deepEqual(after, []);
    const { host, driver } = await started();
    driver.feed(line({ kind: 'send', turn: 1, prompt: 'Start a shell in the background.' }));
    await settle();
    host.harness.emit(...turn1);
    await settle();
    assert.deepEqual(activity(host.take()), ['count 1', 'count 0', 'done 1']);
});

void test('busy: a background shell that fails wakes Claude as one that completes does (recorded)', async () => {
    // claude-2.1.322-fail.jsonl: `sleep 2; exit 3` in the background; its notification says failed, and Claude
    // begins a turn of its own 18 ms later.
    const [turn1 = [], after = []] = recording('fail');
    const { host, driver } = await started();
    driver.feed(line({ kind: 'send', turn: 1, prompt: 'Start a shell in the background.' }));
    await settle();
    host.harness.emit(...turn1);
    await settle();
    assert.deepEqual(activity(host.take()), ['count 1', 'done 1']);
    host.harness.emit(...after);
    await settle();
    assert.deepEqual(activity(host.take()), ['busy true', 'count 0', 'wake', 'busy false']);
});

void test('busy: a stop with no turn open stops each counted task; a stopped one wakes nothing (recorded)', async () => {
    // claude-2.1.322-stopidle.jsonl: after turn 1, stopTask on the background shell: task_notification stopped, and
    // no turn follows (the shell's process was gone 12 s later; closing the harness instead leaves it running).
    const [turn1 = [], after = []] = recording('stopidle');
    const { host, driver } = await started();
    driver.feed(line({ kind: 'send', turn: 1, prompt: 'Start a shell in the background.' }));
    await settle();
    host.harness.emit(...turn1);
    await settle();
    host.take();
    const shell = turn1.find((m) => m.type === 'system' && m.subtype === 'task_started');
    assert.ok(shell?.type === 'system' && 'task_id' in shell);
    driver.feed(line({ kind: 'stop', turn: 1 }));
    await settle();
    assert.deepEqual(host.harness.calls, [`stopTask ${shell.task_id}`]);
    host.harness.emit(...after);
    await settle();
    assert.deepEqual(activity(host.take()), ['count 0']);
});

void test('busy: a stop with no turn open interrupts a turn Claude runs of its own', async () => {
    const { host, driver } = await started();
    driver.feed(line({ kind: 'send', turn: 1, prompt: 'a' }));
    await settle();
    host.harness.emit(result(S));
    await settle();
    host.take();
    // Claude begins a request with no Nexus turn open: busy at once, before anything of the turn arrives.
    host.harness.emit({ ...base, subtype: 'status', status: 'requesting' } as SDKMessage);
    await settle();
    assert.deepEqual(activity(host.take()), ['busy true']);
    driver.feed(line({ kind: 'stop', turn: 2 }));          // not the last turn: nothing
    driver.feed(line({ kind: 'stop', turn: 1 }));
    await settle();
    assert.deepEqual(host.harness.calls, ['interrupt']);
    host.harness.emit(result(S, { subtype: 'error_during_execution', errors: ['interrupted'] }));
    await settle();
    assert.deepEqual(activity(host.take()), ['busy false']);
});

void test('busy: a foreground shell moved to the background counts from then on', async () => {
    const { host, driver } = await started();
    driver.feed(line({ kind: 'send', turn: 1, prompt: 'a' }));
    await settle();
    host.harness.emit(
        { ...base, subtype: 'task_started', task_id: 'sh', run_id: 'r1', task_type: 'local_bash', description: 'build', is_backgrounded: false } as SDKMessage,
        { ...base, subtype: 'task_updated', task_id: 'sh', run_id: 'r1', patch: { is_backgrounded: true } } as SDKMessage,
        result(S));
    await settle();
    assert.deepEqual(activity(host.take()), ['count 1', 'done 1']);
    host.harness.emit({ ...base, subtype: 'task_notification', task_id: 'sh', run_id: 'r1', status: 'completed', output_file: '', summary: 'built' } as SDKMessage);
    await settle();
    assert.deepEqual(activity(host.take()), ['busy true', 'count 0']);
});

void test('busy: a new harness for a changed credential stops the background commands of the old one first', async () => {
    // Closing Claude's process leaves a background shell running (recorded): the new process would count nothing.
    const host = new TestHost();
    host.prepare = (h) => { h.account = { ...kSubscription, tokenSource: 'CLAUDE_CODE_OAUTH_TOKEN_FILE_DESCRIPTOR' }; };
    let changed = false;
    const withCredential: Host = Object.assign(host, {
        refreshCredential: () => Promise.resolve(changed ? 'changed' as const : 'same' as const),
    });
    const driver = new Driver(withCredential, {
        account: 'personal', cwd: '/work', settingSources: [],
        verified: { email: 'personal@example.test', helper: '/test/helper', claude: '/test/claude' },
    });
    driver.start();
    await settle();
    driver.feed(line({ kind: 'send', turn: 1, prompt: 'a' }));
    await settle();
    const first = host.harness;
    first.emit(
        { ...base, subtype: 'task_started', task_id: 'sh', run_id: 'r1', task_type: 'local_bash', description: 'serve', is_backgrounded: true } as SDKMessage,
        { ...base, subtype: 'task_started', task_id: 'ag', run_id: 'r1', task_type: 'local_agent', description: 'look', is_backgrounded: true } as SDKMessage,
        result(S));
    await settle();
    changed = true;
    driver.feed(line({ kind: 'send', turn: 2, prompt: 'b' }));
    await settle();
    assert.equal(host.harnesses.length, 2);
    assert.deepEqual(first.calls, ['stopTask sh', 'close']);
    assert.deepEqual(activity(host.take()), ['count 1', 'count 2', 'done 1', 'count 0']);
    // Claude Code says nothing of it: the AI is told what stopped and why, once, and never that it was a restart.
    assert.deepEqual(host.harness.prompts, [`${stoppedNote('the login was renewed', 1, 1)}\n\nb`]);
    assert.ok(stoppedNote('the login was renewed', 1, 1).startsWith(
        '(nexus: 1 background command and 1 sub-agent of yours stopped: nexus started a new Claude process for this '
        + 'conversation because the login was renewed'));
    host.harness.emit(result(host.harness.start.sessionId ?? host.harness.start.resume ?? S));
    await settle();
    driver.feed(line({ kind: 'send', turn: 3, prompt: 'c' }));
    await settle();
    assert.equal(host.harness.prompts.at(-1), 'c');
});

void test('busy: a new harness for a changed credential with nothing running says nothing to the AI', async () => {
    const host = new TestHost();
    host.prepare = (h) => { h.account = { ...kSubscription, tokenSource: 'CLAUDE_CODE_OAUTH_TOKEN_FILE_DESCRIPTOR' }; };
    let changed = false;
    const withCredential: Host = Object.assign(host, {
        refreshCredential: () => Promise.resolve(changed ? 'changed' as const : 'same' as const),
    });
    const driver = new Driver(withCredential, {
        account: 'personal', cwd: '/work', settingSources: [],
        verified: { email: 'personal@example.test', helper: '/test/helper', claude: '/test/claude' },
    });
    driver.start();
    await settle();
    driver.feed(line({ kind: 'send', turn: 1, prompt: 'a' }));
    await settle();
    host.harness.emit(result(S));
    await settle();
    changed = true;
    driver.feed(line({ kind: 'send', turn: 2, prompt: 'b' }));
    await settle();
    assert.equal(host.harnesses.length, 2);
    assert.deepEqual(host.harness.prompts, ['b']);
});

void test('busy: the driver\'s end stops the background commands first, and leaves agents to the harness\'s close', async () => {
    // Closing Claude's process leaves a background shell running (recorded): on standard input's end, a failure or a
    // refusal, each background command is stopped before the harness is closed and the driver exits.
    const { host, driver } = await started();
    driver.feed(line({ kind: 'send', turn: 1, prompt: 'a' }));
    await settle();
    host.harness.emit(
        { ...base, subtype: 'task_started', task_id: 'sh', run_id: 'r1', task_type: 'local_bash', description: 'serve', is_backgrounded: true } as SDKMessage,
        { ...base, subtype: 'task_started', task_id: 'ag', run_id: 'r1', task_type: 'local_agent', description: 'look', is_backgrounded: true } as SDKMessage,
        result(S));
    await settle();
    host.harness.calls.length = 0;
    driver.end();
    await settle();
    assert.deepEqual(host.harness.calls, ['stopTask sh', 'close']);
    assert.equal(host.exitCode, 0);
});

void test('busy: a task started without is_backgrounded (a Monitor) counts until it ends, and the end stops it', async () => {
    // The SDK sets is_backgrounded only for agents and shells (sdk.d.ts SDKTaskStartedMessage); a Monitor that waits on
    // a log or a remote run outlives its call, so the AI shows working while it waits and a quiet point waits for it
    // (2026-12-02: a restart cut Monitors with nothing counted, and an AI waiting on remote work showed grey).
    const { host, driver } = await started();
    driver.feed(line({ kind: 'send', turn: 1, prompt: 'a' }));
    await settle();
    host.harness.emit(
        { ...base, subtype: 'task_started', task_id: 'mon', run_id: 'r1', task_type: 'monitor', description: 'watch the profile' } as SDKMessage,
        result(S));
    await settle();
    assert.deepEqual(activity(host.take()), ['count 1', 'done 1']);
    host.harness.calls.length = 0;
    driver.end();
    await settle();
    assert.deepEqual(host.harness.calls, ['stopTask mon', 'close']);
});

void test('busy: background_tasks_changed is the running set: a missed end clears, a missed start counts', async () => {
    // The SDK's level signal (sdk.d.ts SDKBackgroundTasksChangedMessage: "REPLACE semantics"): a Monitor whose
    // task_notification never came no longer holds the AI working or a drain open once the level leaves it out
    // (cold review 2026-12-02), and a task in the level whose task_started was missed counts.
    const { host, driver } = await started();
    driver.feed(line({ kind: 'send', turn: 1, prompt: 'a' }));
    await settle();
    host.harness.emit(
        { ...base, subtype: 'task_started', task_id: 'mon', run_id: 'r1', task_type: 'monitor', description: 'watch' } as SDKMessage,
        result(S));
    await settle();
    assert.deepEqual(activity(host.take()), ['count 1', 'done 1']);
    host.harness.emit({ ...base, subtype: 'background_tasks_changed', tasks: [] } as SDKMessage);
    await settle();
    assert.deepEqual(activity(host.take()), ['count 0']);
    host.harness.emit({ ...base, subtype: 'background_tasks_changed', tasks: [
        { task_id: 'sh', run_id: 'r2', task_type: 'local_bash', description: 'tail the log' },
        { task_id: 'w', run_id: 'r3', task_type: 'monitor', description: 'live update', ambient: true },
    ] } as SDKMessage);
    await settle();
    assert.deepEqual(activity(host.take()), ['count 1']);
    // Its start, arriving after the level (the SDK's order is unspecified), changes nothing.
    host.harness.emit({ ...base, subtype: 'task_started', task_id: 'sh', run_id: 'r2', task_type: 'local_bash', description: 'tail the log', is_backgrounded: true } as SDKMessage);
    await settle();
    assert.deepEqual(activity(host.take()), []);
    host.harness.calls.length = 0;
    driver.end();
    await settle();
    assert.deepEqual(host.harness.calls, ['stopTask sh', 'close']);
});

void test('busy: an ambient task never counts, with or without is_backgrounded', async () => {
    const { host, driver } = await started();
    driver.feed(line({ kind: 'send', turn: 1, prompt: 'a' }));
    await settle();
    host.harness.emit(
        { ...base, subtype: 'task_started', task_id: 'w', run_id: 'r1', task_type: 'monitor', description: 'live update', ambient: true } as SDKMessage,
        result(S));
    await settle();
    assert.deepEqual(activity(host.take()), ['done 1']);
});

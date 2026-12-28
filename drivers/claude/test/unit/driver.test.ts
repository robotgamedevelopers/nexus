// Unit tests of the driver's logic against a scripted query (FakeHarness): no process, no clock, no network.

import assert from 'node:assert/strict';
import {readFileSync} from 'node:fs';
import {chmod, mkdtemp, readFile, rm, writeFile} from 'node:fs/promises';
import {tmpdir} from 'node:os';
import {join} from 'node:path';
import { test } from 'node:test';

import type { SDKMessage } from '@anthropic-ai/claude-agent-sdk';

import { Client } from '@modelcontextprotocol/sdk/client/index.js';
import { InMemoryTransport } from '@modelcontextprotocol/sdk/inMemory.js';

import { busSendFailureText, busSendTool, ledgerTools, type LedgerArgs, nativeBusStatus, nativeBusTool, type NativeSend } from '../../src/bus-sender.js';
import {
    Driver, type HarnessStart, kSecretMcpToolName, kSecretToolName, parseArguments, secretMcpServer, toolSummary,
} from '../../src/driver.js';
import type { DriverMessage } from '../../src/protocol.js';
import { childChoiceLine } from '../../src/startup-text.js';
import {
    assistant,
    blockStop,
    init,
    messageStop,
    moreText,
    kSubscription,
    openText,
    rateLimit,
    result,
    streamedText,
    toolUse,
} from '../fake-harness.js';
import { LeakScan } from '../leak-scan.js';
import { line, settle, started, TestHost } from './host.js';

const S = 'session-1';

void test('start: hello first, then the credential and the session, before any prompt', async () => {
    const host = new TestHost();
    const driver = new Driver(host, { account: 'main', cwd: '/work', settingSources: [] });
    driver.start();
    assert.deepEqual(host.out, [{ kind: 'hello', protocol: 1, harness: 'claude', features: ['limit', 'native-bus', 'steer', 'settled', 'check'] }]);
    await settle();
    assert.deepEqual(host.take().slice(1), [
        { kind: 'credential', billing: 'subscription', plan: 'Claude Ultra' },
        { kind: 'session', id: S },
    ]);
    const start = host.harness.start;
    assert.equal(start.sessionId, S);
    assert.equal(start.resume, undefined);
    assert.equal(start.cwd, '/work');
    assert.deepEqual(start.settingSources, []);
    assert.equal(host.exitCode, undefined);
});

void test('child agent counts follow starts and finishes independently of ordinary tools', async () => {
    const { host } = await started();
    const base = {type: 'system', uuid: '00000000-0000-0000-0000-000000000000', session_id: S} as const;
    const start = { ...base, subtype: 'task_started', task_type: 'local_agent', task_id: 'first', description: '' } as const;
    host.harness.emit(start, start, {...start, task_id: 'second'}, {...start, task_id: 'shell', task_type: 'local_bash'},
        {...base, subtype: 'task_notification', task_id: 'first', status: 'completed', output_file: '', summary: ''} as const,
        {...base, subtype: 'task_notification', task_id: 'second', status: 'failed', output_file: '', summary: ''} as const);
    await settle();
    assert.deepEqual(host.take(), [1, 2, 1, 0].map(count => ({kind: 'child-agents', count})));
});

void test('child agent counts follow Claude Code 2.1.322 as it reports them', async () => {
    // Its own task messages, recorded from the SDK's CLI against a scripted Messages API (test/fixtures): two agents in
    // the foreground; one in the background that outlives the parent's turn; a background and a foreground one at
    // once; agents nested two deep; and a stop of the parent with a foreground agent, a background one, or a nested
    // pair running, which ends every one of them. The shells they run are tasks too, and never count.
    const fixtures = join(import.meta.dirname, '..', '..', '..', 'test', 'fixtures');
    const cases: [string, number[]][] = [['fg', [1, 2, 1, 0]], ['bg', [1, 0]], ['mixed', [1, 2, 1, 0]],
        ['stopnest', [1, 2, 1, 0]], ['stopfg', [1, 0]], ['stopbg', [1, 0]]];
    for (const [name, counts] of cases) {
        const { host } = await started();
        const messages = readFileSync(join(fixtures, `claude-2.1.322-${name}.jsonl`), 'utf8').trim().split('\n')
            .map((l) => JSON.parse(l) as Parameters<typeof host.harness.emit>[0]);
        host.harness.emit(...messages);
        await settle();
        assert.deepEqual(host.take().flatMap((m) => m.kind === 'child-agents' ? [m.count] : []), counts, name);
    }
});

void test('each child agent carries its task\'s own description, for nexus_bus_status who', async () => {
    // Claude Code 2.1.322's task_started description (test/fixtures): two agents, then a shell in the background.
    const fixtures = join(import.meta.dirname, '..', '..', '..', 'test', 'fixtures');
    const cases: [string, (string[] | undefined)[]][] = [
        ['fg', [['wait a while'], ['wait a while', 'wait a while'], ['wait a while'], undefined]],
        ['bgshell', [['wait in the background'], undefined]]];
    for (const [name, labels] of cases) {
        const { host } = await started();
        const messages = readFileSync(join(fixtures, `claude-2.1.322-${name}.jsonl`), 'utf8').trim().split('\n')
            .map((l) => JSON.parse(l) as Parameters<typeof host.harness.emit>[0]);
        host.harness.emit(...messages);
        await settle();
        assert.deepEqual(host.take().flatMap((m) => m.kind === 'child-agents' ? [m.labels] : []), labels, name);
    }
    // A description of many lines is one line of at most 120 characters; none said sends the count alone.
    const { host } = await started();
    const base = {type: 'system', uuid: '00000000-0000-0000-0000-000000000000', session_id: S} as const;
    const start = { ...base, subtype: 'task_started', task_type: 'local_agent', task_id: 'long', description: 'a\nb ' + 'x'.repeat(200) } as const;
    host.harness.emit(start, {...start, task_id: 'none', description: ''});
    await settle();
    const said = host.take().flatMap((m) => m.kind === 'child-agents' ? [m.labels ?? []] : []);
    assert.equal(said.length, 2);
    assert.deepEqual(said.map((labels) => labels.map((label) => label.length)), [[120], [120, 0]]);
    assert.ok(!said.flat().some((label) => label.includes('\n')));
});

void test('each agent carries the model it runs, for /agents: its Agent call\'s, then its own messages\'', async () => {
    // The Agent call names a model (an alias) and an effort: the child-agents line at its start says them; the agent's
    // own first message (parent_tool_use_id) names the model it runs, which replaces it, once; a shell and an agent
    // with neither say "". Claude Code reports no sub-agent's effort: it is the one the Agent call named.
    const { host } = await started();
    const base = {type: 'system', uuid: '00000000-0000-0000-0000-000000000000', session_id: S} as const;
    host.harness.emit(toolUse(S, 'm1', 'Agent', { description: 'probe', prompt: 'x', model: 'sonnet', effort: 'medium' }),
        { ...base, subtype: 'task_started', task_type: 'local_agent', task_id: 'a1', tool_use_id: 'tool-m1', description: 'probe' } as const);
    await settle();
    assert.deepEqual(host.take().filter((m) => m.kind === 'child-agents'),
        [{kind: 'child-agents', count: 1, labels: ['probe'], models: ['sonnet'], efforts: ['medium']}]);
    const own = { type: 'assistant', parent_tool_use_id: 'tool-m1', session_id: S, uuid: '00000000-0000-0000-0000-000000000001',
        message: { id: 'sub1', model: 'claude-sonnet-5-5', content: [{ type: 'text', text: 'working' }] } } as unknown as SDKMessage;
    host.harness.emit(own, own);
    await settle();
    assert.deepEqual(host.take().filter((m) => m.kind === 'child-agents'),
        [{kind: 'child-agents', count: 1, labels: ['probe'], models: ['claude-sonnet-5-5'], efforts: ['medium']}]);
    host.harness.emit({ ...base, subtype: 'task_started', task_type: 'local_agent', task_id: 'a2', description: 'plain' } as const);
    await settle();
    assert.deepEqual(host.take().filter((m) => m.kind === 'child-agents'),
        [{kind: 'child-agents', count: 2, labels: ['probe', 'plain'], models: ['claude-sonnet-5-5', ''], efforts: ['medium', '']}]);
    // An effort named by a call that is no Agent call is no child's.
    const other = await started();
    other.host.harness.emit(toolUse(S, 'm2', 'Bash', { command: 'true', effort: 'high' }),
        { ...base, subtype: 'task_started', task_type: 'local_bash', task_id: 'b1', tool_use_id: 'tool-m2', description: 'sh' } as const);
    await settle();
    assert.ok(other.host.take().filter((m) => m.kind === 'child-agents').every((m) => !('efforts' in m)));
});

void test('a shell is labelled only by a description its call named, and at most 1024 labels go', async () => {
    // Claude Code labels a shell whose Bash call named no description with its command: friends never read that, only
    // what it is and the program it runs (re-d1ab5645: 13 "unlabelled" children said nothing of what they were).
    const { host } = await started();
    const base = {type: 'system', uuid: '00000000-0000-0000-0000-000000000000', session_id: S} as const;
    host.harness.emit({ ...base, subtype: 'task_started', task_type: 'local_bash', is_backgrounded: true, task_id: 'sh',
        tool_use_id: 'toolu_none', description: 'cat ~/.ssh/config | grep Host' } as const);
    await settle();
    assert.deepEqual(host.take().filter((m) => m.kind === 'child-agents'),
        [{kind: 'child-agents', count: 1, labels: ['background program: cat']}]);
    // One the SDK's level reports before its task_started: the same.
    host.harness.emit({ ...base, subtype: 'background_tasks_changed', tasks: [
        { task_id: 'sh', task_type: 'local_bash', description: 'cat ~/.ssh/config | grep Host' },
        { task_id: 'sh2', task_type: 'local_bash', description: 'TOKEN=abc /usr/bin/sleep 600' }] } as unknown as SDKMessage);
    await settle();
    assert.deepEqual(host.take().filter((m) => m.kind === 'child-agents'),
        [{kind: 'child-agents', count: 2, labels: ['background program: cat', 'background program: sleep']}]);
    // 1050 agents: the count stays 1050, and the labels and models carry the first 1024.
    const { host: many } = await started();
    for (let i = 0; i < 1050; i++)
        many.harness.emit({ ...base, subtype: 'task_started', task_type: 'local_agent', task_id: `a${i}`, description: `w${i}` } as const);
    await settle();
    const last = many.take().filter((m) => m.kind === 'child-agents').at(-1);
    assert.equal(last?.kind === 'child-agents' ? last.count : -1, 1050);
    assert.equal(last?.kind === 'child-agents' ? last.labels?.length : -1, 1024);
});

void test('a workflow counts as the agents it runs, each by its label and model, and as one with none running', async () => {
    // re-29452ec5: Claude Code registers a workflow as one task (local_workflow) and its agents as none; each workflow
    // showed as one background program, its agents uncounted. Its task_progress carries the whole progress list
    // (workflow_progress, Claude Code 2.1.322): an agent in state "progress", or "start" and not still queued, runs.
    const { host } = await started();
    const base = {type: 'system', uuid: '00000000-0000-0000-0000-000000000000', session_id: S} as const;
    const lines = (): unknown[] => host.take().filter((m) => m.kind === 'child-agents');
    host.harness.emit({ ...base, subtype: 'task_started', task_type: 'local_workflow', task_id: 'w1', tool_use_id: 'tool-w1',
        workflow_name: 'refs', description: 'cd /x && write the references' } as const);
    await settle();
    assert.deepEqual(lines(), [{kind: 'child-agents', count: 1, labels: ['workflow: refs']}]);
    const progress = (list: unknown[]): SDKMessage => ({ ...base, subtype: 'task_progress', task_id: 'w1', tool_use_id: 'tool-w1',
        description: 'Reference: one', usage: {total_tokens: 1, tool_uses: 1, duration_ms: 1}, workflow_progress: list }) as unknown as SDKMessage;
    const agent = (index: number, state: string, more: object = {}): object =>
        ({type: 'workflow_agent', index, label: `card ${String(index)}`, phaseIndex: 1, model: 'claude-opus-5-5', state, ...more});
    host.harness.emit(progress([{type: 'workflow_phase', index: 1, title: 'Reference'},
        agent(1, 'progress'), agent(2, 'start', {startedAt: 2}), agent(3, 'start', {queuedAt: 1}), agent(4, 'done')]));
    await settle();
    assert.deepEqual(lines(), [{kind: 'child-agents', count: 2, labels: ['refs: card 1', 'refs: card 2'],
        models: ['claude-opus-5-5', 'claude-opus-5-5']}]);
    // The same list again says nothing new; a progress with no list leaves what was read.
    host.harness.emit(progress([agent(1, 'progress'), agent(2, 'progress')]));
    host.harness.emit({ ...base, subtype: 'task_progress', task_id: 'w1', description: 'x', usage: {total_tokens: 1, tool_uses: 1, duration_ms: 1} } as unknown as SDKMessage);
    await settle();
    assert.deepEqual(lines(), []);
    // Beside an agent of the main thread's; then every workflow agent done: the workflow counts once, as itself.
    host.harness.emit({ ...base, subtype: 'task_started', task_type: 'local_agent', task_id: 'a1', description: 'probe' } as const);
    await settle();
    assert.deepEqual(lines(), [{kind: 'child-agents', count: 3, labels: ['refs: card 1', 'refs: card 2', 'probe'],
        models: ['claude-opus-5-5', 'claude-opus-5-5', '']}]);
    host.harness.emit(progress([agent(1, 'done'), agent(2, 'error')]));
    await settle();
    assert.deepEqual(lines(), [{kind: 'child-agents', count: 2, labels: ['workflow: refs', 'probe']}]);
    // Its end ends it, agents and all.
    host.harness.emit(progress([agent(1, 'progress')]));
    host.harness.emit({ ...base, subtype: 'task_notification', task_id: 'w1', status: 'completed', output_file: '', summary: 'done' } as unknown as SDKMessage);
    await settle();
    assert.deepEqual(lines().at(-1), {kind: 'child-agents', count: 1, labels: ['probe']});
});

void test('with more than 64 agents, a sub-agent\'s model that changes no agent\'s line writes no child-agents line', async () => {
    // The line goes only when what it says changes: it is compared over the same 1024 agents it carries.
    const { host } = await started();
    const base = {type: 'system', uuid: '00000000-0000-0000-0000-000000000000', session_id: S} as const;
    for (let i = 0; i < 65; i++)
        host.harness.emit({ ...base, subtype: 'task_started', task_type: 'local_agent', task_id: `a${i}`, description: `w${i}` } as const);
    await settle();
    assert.equal(host.take().filter((m) => m.kind === 'child-agents').length, 65);
    // A message from a sub-agent no running task is linked to: the models of the 65 stay as they were.
    host.harness.emit({ type: 'assistant', parent_tool_use_id: 'tool-none', session_id: S, uuid: '00000000-0000-0000-0000-000000000001',
        message: { id: 'sub1', model: 'claude-sonnet-5-5', content: [{ type: 'text', text: 'working' }] } } as unknown as SDKMessage);
    await settle();
    assert.deepEqual(host.take().filter((m) => m.kind === 'child-agents'), []);
});

void test('child agents: an ambient task, a late notification of an older run, and a new harness', async () => {
    const host = new TestHost();
    const driver = new Driver(host, { account: 'main', cwd: '/work', resume: 'gone-3', settingSources: [] });
    driver.start();
    await settle();
    host.take();
    const base = {type: 'system', uuid: '00000000-0000-0000-0000-000000000000', session_id: 'gone-3'} as const;
    const start = { ...base, subtype: 'task_started', task_type: 'local_agent', task_id: 'a', run_id: 'r1', description: '' } as const;
    const end = { ...base, subtype: 'task_notification', task_id: 'a', status: 'completed', output_file: '', summary: '' } as const;
    host.harness.emit(
        // Housekeeping the SDK marks ambient: no activity.
        {...start, task_id: 'memory', ambient: true},
        // Agent a runs, ends, and is given work again: a new run of the same task.
        start, {...end, run_id: 'r1'}, {...start, run_id: 'r2'},
        // The first run's notification, late: it does not end the second.
        {...end, run_id: 'r1'},
        {...start, task_id: 'b', run_id: 'r1'});
    await settle();
    assert.deepEqual(host.take(), [1, 0, 1, 2].map(count => ({kind: 'child-agents', count})));
    // Claude does not know the --resume id: a new harness starts, and the old process, with its agents, is gone.
    driver.feed(line({ kind: 'send', turn: 1, prompt: 'go on' }));
    await settle();
    host.harness.emit(result('gone-3', { subtype: 'error_during_execution', errors: ['No conversation found with session ID: gone-3'] }));
    await settle();
    assert.equal(host.harnesses.length, 2);
    assert.deepEqual(host.take().filter((m) => m.kind === 'child-agents'), [{kind: 'child-agents', count: 0}]);
});

void test('wake: a turn Claude begins itself with a background agent\'s result wakes the AI and is the wake\'s turn', async () => {
    // docs/driver-protocol.md, "Waking the AI". The agent outlives turn 1 (test/fixtures/claude-2.1.322-bg.jsonl);
    // when it ends, Claude begins a turn of its own to give the AI the result, with no Nexus turn open.
    const fixtures = join(import.meta.dirname, '..', '..', '..', 'test', 'fixtures');
    const bg = readFileSync(join(fixtures, 'claude-2.1.322-bg.jsonl'), 'utf8').trim().split('\n')
        .map((l) => ({ ...JSON.parse(l) as object, session_id: S }) as SDKMessage);
    const { host, driver } = await started();
    driver.feed(line({ kind: 'send', turn: 1, prompt: 'Start an agent in the background.' }));
    await settle();
    host.harness.emit(...bg.slice(0, 2), ...streamedText(S, 'm1', ['Started.']), result(S));
    await settle();
    assert.deepEqual(host.take().map((m) => m.kind), ['child-agents', 'text', 'text-end', 'done']);
    host.harness.emit(...bg.slice(2), init(S), ...streamedText(S, 'm2', ['The agent is done.']), result(S));
    await settle();
    // One wake, and nothing of Claude's turn until the server opens the wake's turn.
    const prompt = '1 sub-agent finished:\n- wait a while: done';
    // Busy from the agent's end, before its count falls to zero; not busy once Claude's own turn has ended.
    assert.deepEqual(host.take(), [{ kind: 'busy', busy: true }, { kind: 'child-agents', count: 0 }, { kind: 'wake', prompt },
        { kind: 'busy', busy: false }]);
    driver.feed(line({ kind: 'send', turn: 2, prompt, wake: true }));
    await settle();
    assert.deepEqual(host.take(), [
        { kind: 'text', turn: 2, delta: 'The agent is done.' },
        { kind: 'text-end', turn: 2 },
        { kind: 'done', turn: 2, outcome: 'ok', session_cost_usd: 0.01,
            usage: { input_tokens: 100, output_tokens: 20, cache_read_tokens: 5, cache_write_tokens: 0 } },
    ]);
    // No prompt went to Claude for the wake's turn.
    assert.deepEqual(host.harness.prompts, ['Start an agent in the background.']);
});

void test('wake: a send that crosses the wake carries Claude\'s own turn first, then its prompt; one wake per batch', async () => {
    const base = {type: 'system', uuid: '00000000-0000-0000-0000-000000000000', session_id: S} as const;
    const begun = { ...base, subtype: 'task_started', task_type: 'local_agent', task_id: 'a', description: 'look', is_backgrounded: true } as const;
    const ended = { ...base, subtype: 'task_notification', task_id: 'a', status: 'completed', output_file: '', summary: 'found it' } as const;
    const { host, driver } = await started();
    driver.feed(line({ kind: 'send', turn: 1, prompt: 'Look, in the background.' }));
    await settle();
    host.harness.emit(begun, result(S));
    await settle();
    assert.deepEqual(host.take().map((m) => m.kind), ['child-agents', 'done']);
    host.harness.emit(ended, ...streamedText(S, 'm1', ['Here is ', 'what it found.']));
    await settle();
    assert.deepEqual(host.take(), [{ kind: 'busy', busy: true }, { kind: 'child-agents', count: 0 }, { kind: 'wake', prompt: '1 sub-agent finished:\n- look: found it' }]);
    // The person's prompt crosses the wake: its turn shows Claude's turn, then runs the prompt once that ends.
    driver.feed(line({ kind: 'send', turn: 2, prompt: 'And now?' }));
    await settle();
    assert.deepEqual(host.harness.prompts, ['Look, in the background.']);
    host.harness.emit(result(S));
    await settle();
    assert.deepEqual(host.harness.prompts, ['Look, in the background.', 'And now?']);
    host.harness.emit(...streamedText(S, 'm2', ['Now this.']), result(S));
    await settle();
    assert.deepEqual(host.take().filter((m) => m.kind !== 'text-end'), [
        { kind: 'busy', busy: false },
        { kind: 'text', turn: 2, delta: 'Here is ' },
        { kind: 'text', turn: 2, delta: 'what it found.' },
        { kind: 'text', turn: 2, delta: 'Now this.' },
        { kind: 'done', turn: 2, outcome: 'ok', session_cost_usd: 0.01,
            usage: { input_tokens: 100, output_tokens: 20, cache_read_tokens: 5, cache_write_tokens: 0 } },
    ]);
});

void test('wake: Claude Code 2.1.322 recorded end to end, a background agent finishing after the turn wakes the AI once', async () => {
    // test/fixtures/claude-2.1.322-bgwake.jsonl: the pinned binary through the SDK as the driver runs it, against a
    // fake Messages API, with includePartialMessages. Turn 1 starts a background agent and ends; the agent finishes
    // (its own Bash tasks, stream and notification interleaved); Claude then begins a turn itself: init, status, a
    // streamed reply with no parent tool use, and a result.
    const fixtures = join(import.meta.dirname, '..', '..', '..', 'test', 'fixtures');
    const rec = readFileSync(join(fixtures, 'claude-2.1.322-bgwake.jsonl'), 'utf8').trim().split('\n')
        .map((l) => ({ ...JSON.parse(l) as object, session_id: S }) as SDKMessage);
    const end = rec.findIndex((m) => m.type === 'result') + 1;
    const { host, driver } = await started();
    driver.feed(line({ kind: 'send', turn: 1, prompt: 'Start an agent in the background.' }));
    await settle();
    host.harness.emit(...rec.slice(0, end));
    await settle();
    // The agent's start, then its first message, which names the model it runs (/agents).
    const firstTurn = host.take();
    assert.deepEqual(firstTurn.map((m) => m.kind), ['tool', 'child-agents', 'child-agents', 'text', 'text-end', 'done']);
    assert.deepEqual(firstTurn[2], {kind: 'child-agents', count: 1, labels: ['wait a while'], models: ['claude-opus-5-5']});
    host.harness.emit(...rec.slice(end));
    await settle();
    const prompt = '1 sub-agent finished:\n- wait a while: done';
    // Busy from the agent's end, before its count falls to zero; not busy once Claude's own turn has ended.
    assert.deepEqual(host.take(), [{ kind: 'busy', busy: true }, { kind: 'child-agents', count: 0 }, { kind: 'wake', prompt },
        { kind: 'busy', busy: false }]);
    driver.feed(line({ kind: 'send', turn: 2, prompt, wake: true }));
    await settle();
    assert.deepEqual(host.take().map((m) => m.kind === 'text' ? `text:${m.delta}` : m.kind),
        ['text:The agent is done.', 'text-end', 'done']);
    assert.deepEqual(host.harness.prompts, ['Start an agent in the background.']);
});

void test('a turn: streamed text, a tool, more text, done with the session cost and usage', async () => {
    const { host, driver } = await started();
    driver.feed(line({ kind: 'send', turn: 7, prompt: 'What is in src?' }));
    await settle();
    assert.deepEqual(host.harness.prompts, ['What is in src?']);
    host.harness.emit(
        init(S),
        ...streamedText(S, 'm1', ['Let me ', 'look.']),
        toolUse(S, 'm2', 'Bash', { command: 'ls src', description: 'list' }),
        ...streamedText(S, 'm3', ['It holds the server.']),
        result(S, { cost: 0.021 }),
    );
    await settle();
    assert.deepEqual(host.take(), [
        { kind: 'text', turn: 7, delta: 'Let me ' },
        { kind: 'text', turn: 7, delta: 'look.' },
        { kind: 'text-end', turn: 7 },
        { kind: 'tool', turn: 7, name: 'Bash', summary: 'ls src' },
        { kind: 'text', turn: 7, delta: 'It holds the server.' },
        { kind: 'text-end', turn: 7 },
        { kind: 'done', turn: 7, outcome: 'ok', session_cost_usd: 0.021,
            usage: { input_tokens: 100, output_tokens: 20, cache_read_tokens: 5, cache_write_tokens: 0 } },
    ]);
});

void test('a stop mid-turn interrupts the query; its result closes the turn as stopped', async () => {
    const { host, driver } = await started();
    driver.feed(line({ kind: 'send', turn: 2, prompt: 'Now read every file.' }));
    await settle();
    host.harness.emit(...openText(S, 'm1', 'Reading the first'));
    await settle();
    driver.feed(line({ kind: 'stop', turn: 1 }));       // not the open turn: nothing
    driver.feed(line({ kind: 'stop', turn: 2 }));
    driver.feed(line({ kind: 'stop', turn: 2 }));       // a second stop of the same turn: nothing more
    await settle();
    assert.deepEqual(host.harness.calls, ['interrupt']);
    host.harness.emit(...openText(S, 'm1', ' one').slice(2), blockStop(S), result(S, { subtype: 'error_during_execution', cost: 0.034 }));
    await settle();
    assert.deepEqual(host.take(), [
        { kind: 'text', turn: 2, delta: 'Reading the first' },
        { kind: 'text', turn: 2, delta: ' one' },
        { kind: 'text-end', turn: 2 },
        { kind: 'done', turn: 2, outcome: 'stopped', session_cost_usd: 0.034,
            usage: { input_tokens: 100, output_tokens: 20, cache_read_tokens: 5, cache_write_tokens: 0 } },
    ]);
    driver.feed(line({ kind: 'stop', turn: 2 }));       // for a turn already ended: no answer
    await settle();
    assert.deepEqual(host.take(), []);
    assert.deepEqual(host.harness.calls, ['interrupt']);
});

// Context survives a stop (Glenn, 2026-12-10: "It means stop everything. The only thing not done is clearing the
// context."): the server ends the stopped driver (Supervisor::retire after the blank slate) and starts a fresh one with
// --resume of the session the stopped one reported. The fresh harness resumes that session, and the first prompt after
// the stop goes to it. The fake keeps no transcript of its own: that the resumed session holds the earlier turn is the
// SDK's resume, which the fake cannot show; what it shows is the same session id, and the prompt reaching it.
void test('context survives a stop: the fresh driver resumes the stopped one\'s session, and the next prompt goes there', async () => {
    const { host, driver } = await started();
    driver.feed(line({ kind: 'send', turn: 2, prompt: 'Remember the word ochre.' }));
    await settle();
    host.harness.emit(...openText(S, 'm1', 'Noted'));
    driver.feed(line({ kind: 'stop', turn: 2 }));
    await settle();
    host.harness.emit(blockStop(S), result(S, { subtype: 'error_during_execution' }));
    await settle();
    assert.ok(host.take().some((m) => m.kind === 'done' && m.outcome === 'stopped'));
    assert.ok(host.harness.prompts.some((p) => p.includes('Remember the word ochre.')));
    // The fresh driver, as the server starts it for the next prompt.
    const fresh = new TestHost();
    const next = new Driver(fresh, { account: 'main', cwd: '/work', resume: S, settingSources: [] });
    next.start();
    await settle();
    assert.equal(fresh.harness.start.resume, S);
    assert.ok(fresh.take().some((m) => m.kind === 'session' && m.id === S));
    next.feed(line({ kind: 'send', turn: 3, prompt: 'Which word was it?' }));
    await settle();
    assert.ok(fresh.harness.prompts.some((p) => p.includes('Which word was it?')));
});

void test('the next prompt waits for the interrupt to answer, so it never lands in the next turn', async () => {
    const { host, driver } = await started();
    let answer: () => void = () => undefined;
    const answered = new Promise<undefined>((resolve) => { answer = () => { resolve(undefined); }; });
    host.harness.interrupt = () => { host.harness.calls.push('interrupt'); return answered; };
    driver.feed(line({ kind: 'send', turn: 1, prompt: 'one' }));
    await settle();
    driver.feed(line({ kind: 'stop', turn: 1 }));
    host.harness.emit(result(S, { subtype: 'error_during_execution' }));
    await settle();
    driver.feed(line({ kind: 'send', turn: 2, prompt: 'two' }));
    await settle();
    assert.deepEqual(host.harness.prompts, ['one']);
    answer();
    await settle();
    assert.deepEqual(host.harness.prompts, ['one', 'two']);
});

void test('a stop before the prompt reached the query ends the turn at once; the prompt never goes', async () => {
    let release: () => void = () => undefined;
    const host = new TestHost();
    host.prepare = (h) => {
        h.accountInfo = () => new Promise((resolve) => { release = () => { resolve(kSubscription); }; });
    };
    const driver = new Driver(host, { account: 'main', cwd: '/work', settingSources: [] });
    driver.start();
    driver.feed(line({ kind: 'send', turn: 4, prompt: 'never' }));
    driver.feed(line({ kind: 'stop', turn: 4 }));
    await settle();
    assert.deepEqual(host.take().slice(1), [{ kind: 'done', turn: 4, outcome: 'stopped' }]);
    release();
    await settle();
    assert.deepEqual(host.harness.prompts, []);
    assert.deepEqual(host.harness.calls, []);
});

async function refusedAtStart(account: object): Promise<TestHost> {
    const host = new TestHost();
    host.prepare = (h) => { h.account = account; };
    const driver = new Driver(host, { account: 'main', cwd: '/work', settingSources: [] });
    driver.start();
    driver.feed(line({ kind: 'send', turn: 3, prompt: 'hello' }));
    await settle();
    return host;
}

function errorOf(messages: DriverMessage[]): Extract<DriverMessage, { kind: 'error' }> {
    const e = messages.find((m): m is Extract<DriverMessage, { kind: 'error' }> => m.kind === 'error');
    assert.ok(e !== undefined, `no error in ${JSON.stringify(messages)}`);
    return e;
}

void test('only a subscription session discovers models, before its first prompt', async () => {
    for (const allowed of [false, true]) {
        const host = new TestHost();
        let discoveries = 0;
        let release: () => void = () => undefined;
        host.prepare = h => {
            h.account = allowed ? kSubscription : { ...kSubscription, apiKeySource: 'ANTHROPIC_API_KEY' };
            Object.assign(h, { refreshCatalog: () => {
                discoveries++;
                return new Promise<void>(resolve => { release = resolve; });
            } });
        };
        const driver = new Driver(host, { account: 'main', cwd: '/work', settingSources: [] });
        driver.start();
        driver.feed(line({ kind: 'send', turn: 3, prompt: 'hello' }));
        await settle();
        assert.equal(discoveries, allowed ? 1 : 0);
        assert.deepEqual(host.harness.prompts, []);
        release();
        await settle();
        assert.deepEqual(host.harness.prompts, allowed ? ['hello'] : []);
    }
});

void test('an API key is refused before any prompt reaches Claude', async () => {
    const host = await refusedAtStart({ ...kSubscription, apiKeySource: 'ANTHROPIC_API_KEY' });
    const out = host.take();
    assert.deepEqual(out[1], { kind: 'credential', billing: 'api-key', plan: 'Claude Ultra' });
    const e = errorOf(out);
    assert.equal(e.code, 'no-credential');
    assert.equal(e.turn, 3);
    assert.match(e.cause, /API key/);
    assert.match(e.fix, /CLAUDE_CONFIG_DIR=~\/\.nexus\/server\/accounts\/main claude setup-token/);
    assert.match(e.fix, /accounts\/main\/oauth-token with mode 0600/);
    assert.deepEqual(out[out.length - 1], { kind: 'done', turn: 3, outcome: 'error' });
    assert.equal(host.exitCode, 1);
    assert.deepEqual(host.harness.prompts, []);
    assert.ok(host.harness.calls.includes('close'));
});

void test('another provider is refused', async () => {
    const host = await refusedAtStart({ apiProvider: 'bedrock' });
    const out = host.take();
    assert.deepEqual(out[1], { kind: 'credential', billing: 'api-key' });
    assert.match(errorOf(out).cause, /bedrock/);
    assert.equal(host.exitCode, 1);
    assert.deepEqual(host.harness.prompts, []);
});

void test('no subscription is refused; the account token counts as one only when Claude says it uses it', async () => {
    const none = await refusedAtStart({ apiProvider: 'firstParty' });
    const out = none.take();
    assert.deepEqual(out[1], { kind: 'credential', billing: 'none' });
    assert.equal(errorOf(out).code, 'no-credential');
    assert.equal(none.exitCode, 1);
    assert.deepEqual(none.harness.prompts, []);

    const token = await refusedAtStart({ apiProvider: 'firstParty', tokenSource: 'CLAUDE_CODE_OAUTH_TOKEN' });
    assert.deepEqual(token.take()[1], { kind: 'credential', billing: 'subscription' });
    assert.equal(token.exitCode, undefined);
    assert.deepEqual(token.harness.prompts, ['hello']);

    // The token as the driver hands it over, on a descriptor (wall.ts), is the same subscription login.
    const fd = await refusedAtStart({ apiProvider: 'firstParty', tokenSource: 'CLAUDE_CODE_OAUTH_TOKEN_FILE_DESCRIPTOR' });
    assert.deepEqual(fd.take()[1], { kind: 'credential', billing: 'subscription' });
    assert.equal(fd.exitCode, undefined);
    assert.deepEqual(fd.harness.prompts, ['hello']);
});

void test('an init that names an API key ends the turn and the driver', async () => {
    const { host, driver } = await started();
    driver.feed(line({ kind: 'send', turn: 1, prompt: 'hi' }));
    await settle();
    host.harness.emit(init(S, 'apiKeyHelper'), ...streamedText(S, 'm1', ['never shown']));
    await settle();
    const out = host.take();
    assert.deepEqual(out[0], { kind: 'credential', billing: 'api-key', plan: 'Claude Ultra' });
    assert.equal(errorOf(out).code, 'no-credential');
    assert.equal(errorOf(out).turn, 1);
    assert.deepEqual(out[out.length - 1], { kind: 'done', turn: 1, outcome: 'error' });
    assert.equal(out.filter((m) => m.kind === 'text').length, 0);
    assert.equal(host.exitCode, 1);
    assert.ok(host.harness.calls.includes('close'));
});

void test('paid extra usage (overage) is the account owner\'s choice: the turn goes on, and nothing is shown', async () => {
    // Glenn, 2026-12-12: "I don't even want to see this in nexus OK?": no line to the server, only the driver's log.
    const { host, driver } = await started();
    driver.feed(line({ kind: 'send', turn: 1, prompt: 'hi' }));
    await settle();
    host.harness.emit(rateLimit(S, { isUsingOverage: false }));
    await settle();
    assert.equal(host.take().filter((m) => m.kind === 'error').length, 0);
    host.harness.emit(rateLimit(S, { isUsingOverage: true }), ...streamedText(S, 'm1', ['still here']), result(S));
    await settle();
    const out = host.take();
    assert.equal(out.filter((m) => m.kind === 'error').length, 0);
    assert.ok(!out.some((m) => JSON.stringify(m).includes('extra usage')));
    assert.ok(out.some((m) => m.kind === 'text' && m.delta === 'still here'));
    const last = out[out.length - 1];
    assert.ok(last?.kind === 'done' && last.turn === 1 && last.outcome === 'ok');
    assert.equal(host.exitCode, undefined);
    assert.ok(!host.harness.calls.includes('close'));
    assert.deepEqual(host.logs.filter((l) => l.includes('extra usage')),
        ['nexus-claude-driver: main is now using paid extra usage; the turn goes on']);
});

void test('paid extra usage is logged once per driver process and never written, on every message and turn', async () => {
    const { host, driver } = await started();
    driver.feed(line({ kind: 'send', turn: 1, prompt: 'a' }));
    await settle();
    host.harness.emit(rateLimit(S, { isUsingOverage: true }), rateLimit(S, { overageInUse: true }),
        rateLimit(S, { isUsingOverage: true }), result(S));
    await settle();
    driver.feed(line({ kind: 'send', turn: 2, prompt: 'b' }));
    await settle();
    host.harness.emit(rateLimit(S, { isUsingOverage: true }), result(S));
    await settle();
    const out = host.take();
    assert.equal(out.filter((m) => m.kind === 'error').length, 0);
    assert.deepEqual(out.flatMap((m) => m.kind === 'done' ? [[m.turn, m.outcome]] : []), [[1, 'ok'], [2, 'ok']]);
    assert.equal(host.exitCode, undefined);
    assert.equal(host.logs.filter((l) => l.includes('extra usage')).length, 1);
});

void test('--resume resumes that session and reports it', async () => {
    const host = new TestHost();
    const driver = new Driver(host, { account: 'main', cwd: '/work', resume: 'abc-123', settingSources: [] });
    driver.start();
    await settle();
    assert.equal(host.harness.start.resume, 'abc-123');
    assert.equal(host.harness.start.sessionId, undefined);
    assert.deepEqual(host.take().slice(1), [
        { kind: 'credential', billing: 'subscription', plan: 'Claude Ultra' },
        { kind: 'session', id: 'abc-123' },
    ]);
});

void test('fresh and resumed harnesses receive their standing instructions and optional AI setup guide', async () => {
    for (const resume of [undefined, 'existing']) {
        for (const startupContext of ['', 'standing instructions']) {
            const host = new TestHost();
            const driver = new Driver(host, { account: 'main', cwd: '/work', settingSources: [],
                startupContext, ...(resume === undefined ? {} : { resume }) });
            driver.start();
            await settle();
            const context = host.harness.start.startupContext ?? '';
            assert.ok(context.startsWith(startupContext));
            assert.match(context, /If they choose Nova Seed/);
            assert.match(context, /https:\/\/github\.com\/mas-bandwidth\/nova and its docs\/SEED-CORE\.md/);
        }
    }
});

void test('fresh and resumed primary sessions use only the initial session context, the file-access rule and the child-choice line', async () => {
    // The file-access rule (owner, 2026-11-30: "find / is explicitly forbidden") is every session's, the primary too.
    const rule = readFileSync(new URL('../../../../rpc/nexus_rpc/file-access-rule.txt', import.meta.url), 'utf8').trim();
    // And the child-choice line (owner, 2026-12-18: children on any model, any effort, medium by default).
    const choice = readFileSync(new URL('../../../../rpc/nexus_rpc/child-choice.txt', import.meta.url), 'utf8');
    for (const resume of [undefined, 'existing']) {
        const args = parseArguments(['--account', 'main', '--cwd', '/work', '--primary-context-fd', '3']);
        assert.ok(!('error' in args));
        assert.equal(args.startupContextFd, 3);
        const host = new TestHost();
        const context = 'Help with the current workspace.';
        const driver = new Driver(host, { ...args, startupContext: context, ...(resume ? { resume } : {}) });
        driver.start();
        await settle();
        assert.equal(host.harness.start.startupContext, `${context}\n\n${rule}\n\n${childChoiceLine(choice)}`);
    }
});

void test('a --resume id Claude does not know: a notice, a new session, and the turn goes on', async () => {
    const host = new TestHost();
    host.prepare = (h) => {
        if (h.start.resume !== undefined) {
            h.account = new Error('Claude Code returned an error result: No conversation found with session ID: gone-1');
            h.finish(new Error('Claude Code returned an error result: No conversation found with session ID: gone-1'));
        }
    };
    const driver = new Driver(host, { account: 'main', cwd: '/work', resume: 'gone-1', settingSources: [] });
    driver.start();
    driver.feed(line({ kind: 'send', turn: 5, prompt: 'go on' }));
    await settle();
    assert.equal(host.harnesses.length, 2);
    assert.equal(host.harness.start.sessionId, 'session-1');
    assert.equal(host.harness.start.resume, undefined);
    const out = host.take();
    const e = errorOf(out);
    assert.equal(e.code, 'session-not-found');
    assert.equal(e.turn, 5);
    assert.deepEqual(out.slice(out.indexOf(e) + 1), [
        { kind: 'credential', billing: 'subscription', plan: 'Claude Ultra' },
        { kind: 'session', id: 'session-1' },
    ]);
    assert.deepEqual(host.harness.prompts, ['go on']);
    host.harness.emit(...streamedText('session-1', 'm1', ['fresh']), result('session-1'));
    await settle();
    assert.deepEqual(host.take().map((m) => m.kind), ['text', 'text-end', 'done']);
    assert.equal(host.exitCode, undefined);
});

void test('a --resume id Claude does not know, found after the first send began on a query with mcpServerStatus: the turn goes on', async () => {
    // The SDK's real query has mcpServerStatus, and its accountInfo can answer after the server's first send arrived:
    // the start waited on the check with the old harness in hand, and its prompt goes into the new one all the same.
    const host = new TestHost();
    let lose: (() => void) | undefined;
    host.prepare = (h) => {
        Object.assign(h, {mcpServerStatus: () => Promise.resolve([{name: 'nexus', status: 'connected'}])});
        if (h.start.resume !== undefined) {
            const lost = new Error('Claude Code returned an error result: No conversation found with session ID: gone-1');
            h.accountInfo = () => new Promise((_, reject) => { lose = () => { reject(lost); }; });
        }
    };
    const driver = new Driver(host, { account: 'main', cwd: '/work', resume: 'gone-1', settingSources: [] });
    driver.start();
    driver.feed(line({ kind: 'send', turn: 5, prompt: 'go on' }));
    await settle();
    assert.equal(host.harnesses.length, 1);
    assert.deepEqual(host.take(), [{ kind: 'hello', protocol: 1, harness: 'claude', features: ['limit', 'native-bus', 'steer', 'settled', 'check'] }]);
    assert.ok(lose !== undefined);
    lose();
    await settle();
    assert.equal(host.harnesses.length, 2);
    assert.equal(host.harness.start.resume, undefined);
    const out = host.take();
    const e = errorOf(out);
    assert.equal(e.code, 'session-not-found');
    assert.equal(e.turn, 5);
    assert.deepEqual(out.slice(out.indexOf(e) + 1), [
        { kind: 'credential', billing: 'subscription', plan: 'Claude Ultra' },
        { kind: 'session', id: 'session-1' },
    ]);
    assert.deepEqual(host.harness.prompts, ['go on']);
    host.harness.emit(...streamedText('session-1', 'm1', ['fresh']), result('session-1'));
    await settle();
    assert.deepEqual(host.take().map((m) => m.kind), ['text', 'text-end', 'done']);
    assert.equal(host.exitCode, undefined);
});

void test('model and effort apply from the next send, before its prompt; never inside an open turn', async () => {
    const { host, driver } = await started();
    driver.feed(line({ kind: 'settings', model: 'claude-sonnet-5-5', effort: 'high' }));
    await settle();
    assert.deepEqual(host.harness.calls, []);
    driver.feed(line({ kind: 'send', turn: 1, prompt: 'one' }));
    await settle();
    assert.deepEqual(host.harness.calls, ['model claude-sonnet-5-5', 'effort high']);
    assert.deepEqual(host.harness.prompts, ['one']);
    driver.feed(line({ kind: 'settings', effort: 'low' }));
    await settle();
    assert.deepEqual(host.harness.calls, ['model claude-sonnet-5-5', 'effort high']);
    host.harness.emit(result(S));
    await settle();
    driver.feed(line({ kind: 'send', turn: 2, prompt: 'two' }));
    await settle();
    assert.deepEqual(host.harness.calls, ['model claude-sonnet-5-5', 'effort high', 'effort low']);
    assert.deepEqual(host.harness.prompts, ['one', 'two']);
});

void test('an effort Claude does not have is refused and the rest stays; a model Claude refuses is said', async () => {
    const { host, driver } = await started();
    host.untraced = 'settings Claude refuses';
    host.harness.setModelFails = new Error('unknown model');
    driver.feed(line({ kind: 'settings', model: 'nope', effort: 'extreme' }));
    const out = host.take();
    assert.equal(errorOf(out).code, 'other');
    assert.match(errorOf(out).cause, /extreme/);
    driver.feed(line({ kind: 'send', turn: 1, prompt: 'one' }));
    await settle();
    const e = errorOf(host.take());
    assert.equal(e.code, 'harness');
    assert.equal(e.turn, undefined);
    assert.deepEqual(host.harness.calls, ['model nope']);
    assert.deepEqual(host.harness.prompts, ['one']);
});

void test('start values from the drivers file go to the query', async () => {
    const { host } = await started({ model: 'opus', effort: 'xhigh', settingSources: ['user', 'project'], claudePath: '/bin/claude' });
    const s = host.harness.start;
    assert.equal(s.model, 'opus');
    assert.equal(s.effort, 'xhigh');
    assert.deepEqual(s.settingSources, ['user', 'project']);
    assert.equal(s.claudePath, '/bin/claude');
    assert.equal(s.limited, false);
    assert.deepEqual(s.keepsOut, []);
    const limited = await started({ limit: 'cwd', keepsOut: ['/data'] });
    assert.equal(limited.host.harness.start.limited, true);
    assert.deepEqual(limited.host.harness.start.keepsOut, ['/data']);
});

async function refusedLine(bytes: Uint8Array, opened = false): Promise<TestHost> {
    const { host, driver } = await started();
    host.untraced = 'a line the driver refuses';
    if (opened) {
        driver.feed(line({ kind: 'send', turn: 3, prompt: 'a' }));
        await settle();
    }
    driver.feed(bytes);
    driver.feed(line({ kind: 'send', turn: 50, prompt: 'never read' }));
    await settle();
    return host;
}

void test('a line the driver cannot accept: one protocol error, then exit 3', async () => {
    const cases: [Uint8Array, number | undefined, RegExp, boolean][] = [
        [line({ kind: 'send', turn: 7 }), 7, /prompt/, false],
        [Buffer.from('not json\n'), undefined, /not JSON/, false],
        [line({ kind: 'send', turn: 4, prompt: 'b' }), 4, /while turn 3 is open/, true],
        [line({ kind: 'stop', turn: 1.5 }), undefined, /turn/, false],
    ];
    for (const [bytes, turn, cause, opened] of cases) {
        const host = await refusedLine(bytes, opened);
        const out = host.take();
        const errors = out.filter((m) => m.kind === 'error');
        assert.equal(errors.length, 1, JSON.stringify(out));
        const e = errorOf(out);
        assert.equal(e.code, 'protocol');
        assert.equal(e.turn, turn);
        assert.match(e.cause, cause);
        assert.equal(host.exitCode, 3);
        assert.equal(out.filter((m) => m.kind === 'done').length, 0);
    }
});

void test('a send whose turn does not follow the last one is refused', async () => {
    const { host, driver } = await started();
    host.untraced = 'a line the driver refuses';
    driver.feed(line({ kind: 'send', turn: 5, prompt: 'a' }));
    await settle();
    host.harness.emit(result(S));
    await settle();
    host.take();
    driver.feed(line({ kind: 'send', turn: 5, prompt: 'again' }));
    await settle();
    const e = errorOf(host.take());
    assert.equal(e.code, 'protocol');
    assert.equal(e.turn, 5);
    assert.match(e.cause, /does not follow turn 5/);
    assert.equal(host.exitCode, 3);
});

void test('an unknown kind is skipped; the end of input exits 0 owing no done', async () => {
    const { host, driver } = await started();
    driver.feed(line({ kind: 'pause', turn: 1 }));
    driver.feed(line({ kind: 'send', turn: 1, prompt: 'a' }));
    await settle();
    driver.end();
    await settle();
    assert.deepEqual(host.take(), []);
    assert.equal(host.exitCode, 0);
    assert.ok(host.harness.calls.includes('close'));
});

void test('the usage limit fails the turn with its cause; the driver goes on', async () => {
    const { host, driver } = await started();
    driver.feed(line({ kind: 'send', turn: 1, prompt: 'a' }));
    await settle();
    const said = 'You\'ve hit your weekly limit · resets Nov 14 at 4am';
    host.harness.emit(init(S), assistant(S, 'm1', [{ type: 'text', text: said }], 'rate_limit'),
        result(S, { isError: true, result: said, cost: 0 }));
    await settle();
    const out = host.take();
    assert.deepEqual(out.map((m) => m.kind), ['error', 'done']);
    const e = errorOf(out);
    assert.equal(e.code, 'usage-limit');
    assert.equal(e.turn, 1);
    assert.ok(e.cause.includes(said));
    // The reset time Claude's words name, in the host's zone (New York, EST) since they name none: 4 am is 9:00 UTC.
    assert.equal(e.resets_at, Date.UTC(2026, 10, 14, 9) / 1000);
    assert.deepEqual(out[1], { kind: 'done', turn: 1, outcome: 'error',
        usage: { input_tokens: 100, output_tokens: 20, cache_read_tokens: 5, cache_write_tokens: 0 } });
    assert.equal(host.exitCode, undefined);
});

void test('a reported Fable cap is a model choice; a transient throttle stays an ordinary error', async () => {
    for (const [message, code] of [['Fable limit reached', 'model-limit'], ['Too many requests', 'rate-limit']] as const) {
        const { host, driver } = await started();
        driver.feed(line({ kind: 'send', turn: 1, prompt: 'continue' }));
        await settle();
        host.harness.emit(init(S), assistant(S, 'm1', [{ type: 'text', text: message }], 'rate_limit'),
            result(S, { isError: true, result: message, cost: 0 }));
        await settle();
        assert.equal(errorOf(host.take()).code, code);
    }
});

void test('"switch to another model" is a model limit, whatever window the rejection names (Glenn, 2026-12-02)', async () => {
    // The text Claude gave when Fable's credits ran out on an account with credits on its other models.
    const said = 'You\'re out of usage credits. Switch to another model to continue.';
    for (const window of [undefined, 'seven_day_fable', 'seven_day_opus', 'overage'] as const) {
        const { host, driver } = await started();
        driver.feed(line({ kind: 'send', turn: 1, prompt: 'continue' }));
        await settle();
        host.harness.emit(init(S), assistant(S, 'm1', [{ type: 'text', text: said }], 'rate_limit'),
            ...(window ? [rateLimit(S, { status: 'rejected', rateLimitType: window })] : []),
            result(S, { isError: true, result: said, cost: 0 }));
        await settle();
        const e = errorOf(host.take());
        assert.equal(e.code, 'model-limit', `window ${window ?? 'none'}`);
        assert.equal(e.resets_at, undefined);
    }
    // Out of usage credits with no word of another model stays the account's limit.
    const { host, driver } = await started();
    driver.feed(line({ kind: 'send', turn: 1, prompt: 'continue' }));
    await settle();
    host.harness.emit(init(S), assistant(S, 'm1', [{ type: 'text', text: 'You\'re out of usage credits.' }], 'rate_limit'),
        result(S, { isError: true, result: 'You\'re out of usage credits.', cost: 0 }));
    await settle();
    assert.equal(errorOf(host.take()).code, 'usage-limit');
});

void test('an overloaded provider is a throttle, not a failure to recover from', async () => {
    // Owner, 2026-11-30: "I would like you to avoid doing things like refreshing the token twice or anything else like that."
    const { host, driver } = await started();
    driver.feed(line({ kind: 'send', turn: 1, prompt: 'continue' }));
    await settle();
    host.harness.emit(init(S), assistant(S, 'm1', [{ type: 'text', text: 'Overloaded' }], 'server_error'),
        result(S, { isError: true, result: 'Overloaded', cost: 0 }));
    await settle();
    assert.equal(errorOf(host.take()).code, 'rate-limit');
});

void test('the rejected subscription window scopes a failed turn, even when it follows the assistant error', async () => {
    for (const [window, code] of [['five_hour', 'usage-limit'], ['seven_day_fable', 'model-limit'],
        ['seven_day_opus', 'rate-limit']] as const) {
        const { host, driver } = await started();
        driver.feed(line({ kind: 'send', turn: 1, prompt: 'continue' }));
        await settle();
        host.harness.emit(init(S), assistant(S, 'm1', [{ type: 'text', text: 'Too many requests' }], 'rate_limit'),
            rateLimit(S, { status: 'rejected', rateLimitType: window }),
            result(S, { isError: true, result: 'Too many requests', cost: 0 }));
        await settle();
        assert.equal(errorOf(host.take()).code, code);
    }
});

void test('a throttle carries the wait Claude stated, and only as Claude said it', async () => {
    // Owner, 2026-11-30: no load on a provider nobody asked for; the server holds what the person did not ask for until
    // the stated wait passes.
    const cases: [object, number | undefined][] = [
        [{ status: 'rejected', rateLimitType: 'seven_day_opus', resetsAt: 1796090400 }, 1796090400],
        [{ status: 'rejected', rateLimitType: 'seven_day_opus' }, undefined],
    ];
    for (const [info, resets] of cases) {
        const { host, driver } = await started();
        driver.feed(line({ kind: 'send', turn: 1, prompt: 'continue' }));
        await settle();
        host.harness.emit(init(S), assistant(S, 'm1', [{ type: 'text', text: 'Too many requests' }], 'rate_limit'),
            rateLimit(S, info), result(S, { isError: true, result: 'Too many requests', cost: 0 }));
        await settle();
        const e = errorOf(host.take());
        assert.equal(e.code, 'rate-limit');
        assert.equal(e.resets_at, resets);
    }
});

void test('out of credits: the usage limit carries when the rejected window resets, and only as Claude said it', async () => {
    // Glenn, 2026-11-30: "if you can show something nice as well in the bubble like "Resets at <date and time>"".
    const cases: [object, number | undefined][] = [
        [{ status: 'rejected', rateLimitType: 'five_hour', resetsAt: 1796090400 }, 1796090400],
        [{ status: 'rejected', rateLimitType: 'seven_day' }, undefined],
        [{ status: 'rejected', rateLimitType: 'five_hour', resetsAt: -5 }, undefined],
    ];
    for (const [info, resets] of cases) {
        const { host, driver } = await started();
        driver.feed(line({ kind: 'send', turn: 1, prompt: 'continue' }));
        await settle();
        host.harness.emit(init(S), assistant(S, 'm1', [{ type: 'text', text: 'Usage limit reached' }], 'rate_limit'),
            rateLimit(S, info), result(S, { isError: true, result: 'Usage limit reached', cost: 0 }));
        await settle();
        const e = errorOf(host.take());
        assert.equal(e.code, 'usage-limit');
        assert.equal(e.resets_at, resets);
    }
    // A model limit is no out-of-credits: it carries no reset time.
    const { host, driver } = await started();
    driver.feed(line({ kind: 'send', turn: 1, prompt: 'continue' }));
    await settle();
    host.harness.emit(init(S), assistant(S, 'm1', [{ type: 'text', text: 'Too many requests' }], 'rate_limit'),
        rateLimit(S, { status: 'rejected', rateLimitType: 'seven_day_fable', resetsAt: 1796090400 }),
        result(S, { isError: true, result: 'Too many requests', cost: 0 }));
    await settle();
    const m = errorOf(host.take());
    assert.equal(m.code, 'model-limit');
    assert.equal(m.resets_at, undefined);
});

void test('out of credits: with no rejected window, the reset time is the one Claude\'s message names, with its zone', async () => {
    // Glenn, 2026-12-01: "Aurora is out of credits. I'd love to see when she resets!" The server log of that day:
    // "rate_limit: You've hit your weekly limit · resets Dec 3 at 12am (America/New_York)".
    const cases: [string, number | undefined][] = [
        ['You\'ve hit your weekly limit · resets Dec 3 at 12am (America/New_York)', Date.UTC(2026, 11, 3, 5) / 1000],
        ['You\'ve hit your session limit · resets 5pm (Europe/London)', Date.UTC(2026, 11, 1, 17) / 1000],
        ['You\'ve hit your weekly limit · resets soon', undefined],
        ['You\'ve hit your weekly limit · resets Dec 3 at 12am (Mars/Olympus_Mons)', undefined],
    ];
    for (const [said, resets] of cases) {
        const { host, driver } = await started();
        host.nowMs = Date.UTC(2026, 11, 1, 15);
        driver.feed(line({ kind: 'send', turn: 1, prompt: 'continue' }));
        await settle();
        host.harness.emit(init(S), assistant(S, 'm1', [{ type: 'text', text: said }], 'rate_limit'),
            result(S, { isError: true, result: said, cost: 0 }));
        await settle();
        const e = errorOf(host.take());
        assert.equal(e.code, 'usage-limit', said);
        assert.equal(e.resets_at, resets, said);
    }
    // The rejected window's own time comes first.
    const { host, driver } = await started();
    driver.feed(line({ kind: 'send', turn: 1, prompt: 'continue' }));
    await settle();
    const said = 'You\'ve hit your weekly limit · resets Nov 14 at 4am (America/New_York)';
    host.harness.emit(init(S), assistant(S, 'm1', [{ type: 'text', text: said }], 'rate_limit'),
        rateLimit(S, { status: 'rejected', rateLimitType: 'seven_day', resetsAt: 1796090400 }),
        result(S, { isError: true, result: said, cost: 0 }));
    await settle();
    assert.equal(errorOf(host.take()).resets_at, 1796090400);
});

void test('a login that fails ends the turn and the driver with no-credential', async () => {
    const { host, driver } = await started();
    driver.feed(line({ kind: 'send', turn: 1, prompt: 'a' }));
    await settle();
    host.harness.emit(assistant(S, 'm1', [{ type: 'text', text: 'Not logged in' }], 'authentication_failed'),
        result(S, { isError: true, result: 'Not logged in' }));
    await settle();
    const out = host.take();
    assert.deepEqual(out.map((m) => m.kind), ['error', 'done']);
    assert.equal(errorOf(out).code, 'no-credential');
    assert.equal(host.exitCode, 1);
});

void test('a login that fails for want of a network is no lost login: unreachable, and the driver goes on', async () => {
    // The Studio, 2026-12-03, at boot: DNS not up. A refused login with a network cause beside it is "can't reach
    // Anthropic" (reach.ts): the server retries the turn, and the login stays.
    const { host, driver } = await started();
    driver.feed(line({ kind: 'send', turn: 1, prompt: 'a' }));
    await settle();
    const said = 'OAuth token refresh failed: getaddrinfo ENOTFOUND console.anthropic.com';
    host.harness.emit(assistant(S, 'm1', [{ type: 'text', text: said }], 'authentication_failed'),
        result(S, { isError: true, result: said }));
    await settle();
    const out = host.take();
    assert.deepEqual(out.map((m) => m.kind), ['error', 'done']);
    assert.equal(errorOf(out).code, 'unreachable');
    assert.match(errorOf(out).cause, /^Can't reach Anthropic \(no DNS answer\)/);
    assert.equal(host.exitCode, undefined);
});

void test('an error result: its cause, then done error; the session cost stays at its last known value', async () => {
    const { host, driver } = await started();
    driver.feed(line({ kind: 'send', turn: 1, prompt: 'a' }));
    await settle();
    host.harness.emit(result(S, { cost: 0.5 }));
    await settle();
    driver.feed(line({ kind: 'send', turn: 2, prompt: 'b' }));
    await settle();
    host.harness.emit(result(S, { subtype: 'error_max_turns', errors: ['too many turns'], cost: 0 }));
    await settle();
    const out = host.take();
    assert.match(errorOf(out).cause, /too many turns/);
    const done = out[out.length - 1];
    assert.ok(done?.kind === 'done');
    assert.equal(done.outcome, 'error');
    assert.equal(done.session_cost_usd, 0.5);
});

void test('the harness failing after the start: the cause with the open turn, then exit 1 owing no done', async () => {
    const { host, driver } = await started();
    driver.feed(line({ kind: 'send', turn: 9, prompt: 'a' }));
    await settle();
    host.harness.finish(new Error('the CLI crashed'));
    await settle();
    const out = host.take();
    assert.deepEqual(out.map((m) => m.kind), ['error']);
    assert.equal(errorOf(out).turn, 9);
    assert.match(errorOf(out).cause, /crashed/);
    assert.equal(host.exitCode, 1);
});

void test('an interrupt Claude refuses: the cause, then exit 1', async () => {
    const { host, driver } = await started();
    host.harness.interruptFails = new Error('no');
    driver.feed(line({ kind: 'send', turn: 1, prompt: 'a' }));
    await settle();
    driver.feed(line({ kind: 'stop', turn: 1 }));
    await settle();
    assert.match(errorOf(host.take()).cause, /did not stop/);
    assert.equal(host.exitCode, 1);
});

void test('whole characters: a pair split across deltas is written together', async () => {
    const { host, driver } = await started();
    driver.feed(line({ kind: 'send', turn: 1, prompt: 'a' }));
    await settle();
    const face = '\u{1F600}';
    host.harness.emit(...streamedText(S, 'm1', ['hi ' + face.slice(0, 1), face.slice(1) + '!']), result(S));
    await settle();
    const texts = host.take().flatMap((m) => (m.kind === 'text' ? [m.delta] : []));
    assert.deepEqual(texts, ['hi ', face + '!']);
    assert.ok(texts.every((t) => t.isWellFormed()));
});

void test('a content_block_stop mid-word does not split the reply into two text blocks', async () => {
    // Claude closes a content block in the middle of a word and continues it in the next one
    // ("sc" | "oring"). That stop is not a paragraph: one text block is stored, so the window
    // has no second entry to draw a gap between.
    const { host, driver } = await started();
    driver.feed(line({ kind: 'send', turn: 1, prompt: 'a' }));
    await settle();
    host.harness.emit(
        ...openText(S, 'm1', 'her count needs the sc'),
        blockStop(S),
        ...moreText(S, 'oring receipts'),
        messageStop(S),
        result(S),
    );
    await settle();
    assert.deepEqual(host.take().flatMap((m) => (m.kind === 'text' || m.kind === 'text-end' ? [m] : [])), [
        { kind: 'text', turn: 1, delta: 'her count needs the sc' },
        { kind: 'text', turn: 1, delta: 'oring receipts' },
        { kind: 'text-end', turn: 1 },
    ]);
});

void test('a subagent\'s stream is dropped; Claude\'s messages after a turn\'s result never reach that turn but wake the AI', async () => {
    const { host, driver } = await started();
    driver.feed(line({ kind: 'send', turn: 1, prompt: 'a' }));
    await settle();
    const sub = streamedText(S, 'sub', ['inside a subagent']).map((m) => ({ ...m, parent_tool_use_id: 'tool-1' }));
    host.harness.emit(...sub, result(S), ...streamedText(S, 'm9', ['after the result']), toolUse(S, 'm10', 'Read', { file_path: '/x' }));
    await settle();
    assert.deepEqual(host.take().map((m) => m.kind), ['done', 'busy', 'wake']);
});

void test('text that arrived only in an assistant message is still written', async () => {
    const { host, driver } = await started();
    driver.feed(line({ kind: 'send', turn: 1, prompt: 'a' }));
    await settle();
    host.harness.emit(assistant(S, 'm1', [{ type: 'text', text: 'whole' }]), result(S));
    await settle();
    assert.deepEqual(host.take().slice(0, 2), [{ kind: 'text', turn: 1, delta: 'whole' }, { kind: 'text-end', turn: 1 }]);
});

void test('settings sent with a turn stopped before its prompt went in carry to the next turn', async () => {
    let release: () => void = () => undefined;
    const host = new TestHost();
    host.prepare = (h) => {
        h.accountInfo = () => new Promise((resolve) => { release = () => { resolve(kSubscription); }; });
    };
    const driver = new Driver(host, { account: 'main', cwd: '/work', settingSources: [] });
    driver.start();
    driver.feed(line({ kind: 'settings', model: 'opus', effort: 'low' }));
    driver.feed(line({ kind: 'send', turn: 1, prompt: 'a' }));
    driver.feed(line({ kind: 'stop', turn: 1 }));
    release();
    await settle();
    driver.feed(line({ kind: 'settings', effort: 'max' }));
    driver.feed(line({ kind: 'send', turn: 2, prompt: 'b' }));
    await settle();
    assert.deepEqual(host.harness.calls, ['model opus', 'effort max']);
    assert.deepEqual(host.harness.prompts, ['b']);
});

void test('a refusal mid-turn closes the open text block before its done', async () => {
    const { host, driver } = await started();
    driver.feed(line({ kind: 'send', turn: 1, prompt: 'a' }));
    await settle();
    host.harness.emit(...openText(S, 'm1', 'partial'), init(S, 'apiKeyHelper'));
    await settle();
    assert.deepEqual(host.take().map((m) => m.kind), ['text', 'credential', 'text-end', 'error', 'done']);
    assert.equal(host.exitCode, 1);
});

void test('a stop before the query took the prompt withdraws it: no interrupt, nothing runs', async () => {
    const { host, driver } = await started({}, (h) => { h.holdPrompts = true; });
    driver.feed(line({ kind: 'send', turn: 1, prompt: 'a' }));
    await settle();
    driver.feed(line({ kind: 'stop', turn: 1 }));
    await settle();
    assert.deepEqual(host.take(), [{ kind: 'done', turn: 1, outcome: 'stopped' }]);
    host.harness.takePrompts();
    driver.feed(line({ kind: 'send', turn: 2, prompt: 'b' }));
    await settle();
    assert.deepEqual(host.harness.calls, []);
    assert.deepEqual(host.harness.prompts, ['b']);
});

void test('a --resume id Claude finds unknown only when the turn starts: a new session, and the prompt goes there', async () => {
    const host = new TestHost();
    const driver = new Driver(host, { account: 'main', cwd: '/work', resume: 'gone-2', settingSources: [] });
    driver.start();
    await settle();
    host.take();
    driver.feed(line({ kind: 'send', turn: 3, prompt: 'go on' }));
    await settle();
    const first = host.harness;
    assert.deepEqual(first.prompts, ['go on']);
    first.emit(result('gone-2', { subtype: 'error_during_execution', errors: ['No conversation found with session ID: gone-2'] }));
    first.finish(new Error('Claude Code returned an error result: No conversation found with session ID: gone-2'));
    await settle();
    assert.equal(host.harnesses.length, 2);
    assert.deepEqual(host.harness.prompts, ['go on']);
    const out = host.take();
    assert.equal(errorOf(out).code, 'session-not-found');
    assert.equal(errorOf(out).turn, 3);
    assert.ok(out.some((m) => m.kind === 'session' && m.id === 'session-1'));
    assert.ok(!out.some((m) => m.kind === 'done'));
    host.harness.emit(result('session-1'));
    await settle();
    assert.deepEqual(host.take().map((m) => m.kind), ['done']);
    assert.equal(host.exitCode, undefined);
});

void test('a stopped resume stays pending only if the result reports the session missing', async () => {
    const why = 'No conversation found with session ID: kept';
    for (const missing of [true, false]) {
        const { host, driver } = await started({ resume: 'kept' });
        const first = host.harness;
        driver.feed(line({ kind: 'send', turn: 1, prompt: 'first' }));
        await settle();
        driver.feed(line({ kind: 'stop', turn: 1 }));
        await settle();
        first.emit(result('kept', { subtype: 'error_during_execution', errors: [missing ? why : 'Interrupted'] }));
        await settle();
        assert.ok(host.take().some((m) => m.kind === 'done' && m.outcome === 'stopped'));
        assert.equal(host.harnesses.length, 1);
        driver.feed(line({ kind: 'send', turn: 2, prompt: 'second' }));
        await settle();
        first.emit(result('kept', { subtype: 'error_during_execution', errors: [why] }));
        await settle();
        assert.equal(errorOf(host.take()).code, missing ? 'session-not-found' : 'harness');
        assert.equal(host.harnesses.length, missing ? 2 : 1);
        if (missing) assert.deepEqual(host.harness.prompts, ['second']);
    }
});

void test('a replacement process has to confirm the resume again', async () => {
    const host = new TestHost();
    let failed = false;
    host.prepare = (h) => {
        const initial = host.harnesses.length === 1;
        Object.assign(h, { mcpServerStatus: () => Promise.resolve([{
            name: 'nexus', status: initial && failed ? 'failed' : 'connected', error: 'drop',
        }]) });
    };
    const driver = new Driver(host, { account: 'main', cwd: '/work', resume: 'kept', settingSources: [] });
    driver.start();
    await settle();
    driver.feed(line({ kind: 'send', turn: 1, prompt: 'first' }));
    await settle();
    host.harness.emit(result('kept'));
    await settle();
    failed = true;
    driver.feed(line({ kind: 'send', turn: 2, prompt: 'second' }));
    await settle();
    assert.equal(host.harnesses.length, 2);
    assert.equal(host.harness.start.resume, 'kept');
    host.harness.emit(result('kept', { subtype: 'error_during_execution',
        errors: ['No conversation found with session ID: kept'] }));
    await settle();
    assert.equal(host.harnesses.length, 3);
    assert.deepEqual(host.harness.prompts, ['second']);
});

void test('a missing conversation after the resumed query answered never replaces the session or replays a prompt', async () => {
    for (const source of ['result', 'stream']) {
        const { host, driver } = await started({ resume: 'kept' });
        const first = host.harness;
        driver.feed(line({ kind: 'send', turn: 1, prompt: 'first' }));
        await settle();
        first.emit(result('kept'));
        await settle();
        assert.ok(host.take().some((m) => m.kind === 'done' && m.outcome === 'ok'));

        driver.feed(line({ kind: 'send', turn: 2, prompt: 'second' }));
        await settle();
        const why = 'No conversation found with session ID: kept';
        if (source === 'result') {
            first.emit(result('kept', { subtype: 'error_during_execution', errors: [why] }));
        } else {
            first.finish(new Error(why));
        }
        await settle();
        const out = host.take();
        assert.equal(host.harnesses.length, 1);
        assert.deepEqual(first.prompts, ['first', 'second']);
        assert.ok(!out.some((m) => m.kind === 'session'));
        assert.equal(errorOf(out).code, 'harness');
        assert.equal(errorOf(out).turn, 2);
        if (source === 'result') {
            assert.ok(out.some((m) => m.kind === 'done' && m.turn === 2 && m.outcome === 'error'));
            assert.equal(host.exitCode, undefined);
        } else {
            assert.ok(!out.some((m) => m.kind === 'done'));
            assert.equal(host.exitCode, 1);
        }
    }
});

void test('a model Claude cannot run goes back to the one before from the next turn', async () => {
    const { host, driver } = await started({ model: 'opus' });
    host.untraced = 'a model Claude cannot run';
    driver.feed(line({ kind: 'settings', model: 'no-such-model' }));
    driver.feed(line({ kind: 'send', turn: 1, prompt: 'a' }));
    await settle();
    host.harness.emit(assistant(S, 'm1', [{ type: 'text', text: 'model not found' }], 'model_not_found'), result(S, { isError: true }));
    await settle();
    assert.match(errorOf(host.take()).cause, /goes back to opus/);
    driver.feed(line({ kind: 'send', turn: 2, prompt: 'b' }));
    await settle();
    assert.deepEqual(host.harness.calls, ['model no-such-model', 'model opus']);
});

void test('a token source that is an API key or auth token is refused', async () => {
    for (const tokenSource of ['ANTHROPIC_AUTH_TOKEN', 'apiKeyHelper']) {
        const host = await refusedAtStart({ ...kSubscription, tokenSource });
        assert.deepEqual(host.take()[1], { kind: 'credential', billing: 'api-key', plan: 'Claude Ultra' });
        assert.equal(host.exitCode, 1);
        assert.deepEqual(host.harness.prompts, []);
    }
    const odd = await refusedAtStart({ apiProvider: 'firstParty', tokenSource: 'something-else' });
    assert.deepEqual(odd.take()[1], { kind: 'credential', billing: 'none' });
    assert.equal(odd.exitCode, 1);
});

// ---- Found by the model (models/ClaudeDriver.tla) ----

void test('settings carried by a turn stopped before it began reach the very next turn, even one sent at once', async () => {
    let release: () => void = () => undefined;
    const host = new TestHost();
    host.prepare = (h) => {
        h.accountInfo = () => new Promise((resolve) => { release = () => { resolve(kSubscription); }; });
    };
    const driver = new Driver(host, { account: 'main', cwd: '/work', settingSources: [] });
    driver.start();
    driver.feed(line({ kind: 'settings', model: 'opus' }));
    driver.feed(line({ kind: 'send', turn: 1, prompt: 'a' }));
    driver.feed(line({ kind: 'stop', turn: 1 }));
    driver.feed(line({ kind: 'send', turn: 2, prompt: 'b' }));
    release();
    await settle();
    assert.deepEqual(host.harness.calls, ['model opus']);
    assert.deepEqual(host.harness.prompts, ['b']);
});

void test('a --resume id lost once the turn began: the new session runs with the settings in use', async () => {
    const host = new TestHost();
    const driver = new Driver(host, { account: 'main', cwd: '/work', resume: 'gone-3', model: 'opus', effort: 'low', settingSources: [] });
    driver.start();
    await settle();
    driver.feed(line({ kind: 'settings', model: 'sonnet', effort: 'max' }));
    driver.feed(line({ kind: 'send', turn: 1, prompt: 'a' }));
    await settle();
    assert.deepEqual(host.harness.calls, ['model sonnet', 'effort max']);
    host.harness.emit(result('gone-3', { subtype: 'error_during_execution', errors: ['No conversation found with session ID: gone-3'] }));
    await settle();
    assert.equal(host.harnesses.length, 2);
    assert.equal(host.harness.start.model, 'sonnet');
    assert.equal(host.harness.start.effort, 'max');
    assert.deepEqual(host.harness.prompts, ['a']);
});

void test('a stopped turn whose --resume id is lost before its result still gets its done', async () => {
    const host = new TestHost();
    const driver = new Driver(host, { account: 'main', cwd: '/work', resume: 'gone-4', settingSources: [] });
    driver.start();
    await settle();
    driver.feed(line({ kind: 'send', turn: 1, prompt: 'a' }));
    await settle();
    driver.feed(line({ kind: 'stop', turn: 1 }));
    await settle();
    host.take();
    host.harness.finish(new Error('Claude Code returned an error result: No conversation found with session ID: gone-4'));
    await settle();
    const out = host.take();
    assert.equal(errorOf(out).code, 'session-not-found');
    assert.deepEqual(out.filter((m) => m.kind === 'done'), [{ kind: 'done', turn: 1, outcome: 'stopped' }]);
    assert.deepEqual(host.harness.prompts, []);
    driver.feed(line({ kind: 'send', turn: 2, prompt: 'b' }));
    await settle();
    assert.deepEqual(host.harness.prompts, ['b']);
});

void test('a --resume id lost with a text block open: the block is ended before the notice', async () => {
    const host = new TestHost();
    const driver = new Driver(host, { account: 'main', cwd: '/work', resume: 'gone-5', settingSources: [] });
    driver.start();
    await settle();
    driver.feed(line({ kind: 'send', turn: 1, prompt: 'a' }));
    await settle();
    host.take();
    host.harness.emit(...openText('gone-5', 'm1', 'part'));
    await settle();
    host.harness.finish(new Error('Claude Code returned an error result: No conversation found with session ID: gone-5'));
    await settle();
    assert.deepEqual(host.take().map((m) => m.kind).slice(0, 3), ['text', 'text-end', 'error']);
});

void test('a --resume id lost while settings are applied: the prompt waits for the new session\'s credential check', async () => {
    let applied: () => void = () => undefined;
    let release: () => void = () => undefined;
    const host = new TestHost();
    host.prepare = (h) => {
        if (h.start.resume === undefined) {
            h.accountInfo = () => new Promise((resolve) => { release = () => { resolve(kSubscription); }; });
        } else {
            h.setModel = (m) => { h.calls.push(`model ${m ?? ''}`); return new Promise((resolve) => { applied = resolve; }); };
        }
    };
    const driver = new Driver(host, { account: 'main', cwd: '/work', resume: 'gone-6', settingSources: [] });
    driver.start();
    await settle();
    driver.feed(line({ kind: 'settings', model: 'sonnet' }));
    driver.feed(line({ kind: 'send', turn: 1, prompt: 'a' }));
    await settle();
    const first = host.harness;
    first.finish(new Error('Claude Code returned an error result: No conversation found with session ID: gone-6'));
    await settle();
    applied();
    await settle();
    assert.equal(host.harnesses.length, 2);
    assert.deepEqual(host.harness.prompts, []);
    assert.deepEqual(first.prompts, []);
    release();
    await settle();
    assert.deepEqual(host.harness.prompts, ['a']);
    assert.equal(host.harness.start.model, 'sonnet');
});

void test('parseArguments', () => {
    assert.deepEqual(parseArguments(['--account', 'a', '--cwd', '/w']), { account: 'a', cwd: '/w', settingSources: [] });
    for (const first of ['--startup-context-fd', '--primary-context-fd']) {
        for (const second of ['--startup-context-fd', '--primary-context-fd']) {
            assert.ok('error' in parseArguments(['--account', 'a', '--cwd', '/w', first, '3', second, '4']));
        }
    }
    assert.deepEqual(parseArguments(['--cwd', '/w', '--account', 'a', '--resume', 'abc', '--effort', 'max', '--setting-sources', 'user,local']),
        { account: 'a', cwd: '/w', resume: 'abc', effort: 'max', settingSources: ['user', 'local'] });
    // The server's --limit cwd: the one limit there is.
    assert.deepEqual(parseArguments(['--account', 'a', '--cwd', '/w', '--limit', 'cwd']),
        { account: 'a', cwd: '/w', limit: 'cwd', settingSources: [] });
    // The server's --keep-out, one per directory of ais.json's "limit_keeps_out": only with --limit cwd, each
    // absolute and not the root.
    assert.deepEqual(parseArguments(['--account', 'a', '--cwd', '/w', '--limit', 'cwd', '--keep-out', '/data', '--keep-out', '/net']),
        { account: 'a', cwd: '/w', limit: 'cwd', settingSources: [], keepsOut: ['/data', '/net'] });
    const keepAlone = parseArguments(['--account', 'a', '--cwd', '/w', '--keep-out', '/data']);
    assert.ok('error' in keepAlone && keepAlone.error.includes('comes with --limit cwd'));
    for (const dir of ['data', '/', '/data/[ab]', '/data/*']) {
        const r = parseArguments(['--account', 'a', '--cwd', '/w', '--limit', 'cwd', '--keep-out', dir]);
        assert.ok('error' in r && r.error.includes('not an absolute directory'), dir);
    }
    const unknownLimit = parseArguments(['--account', 'a', '--cwd', '/w', '--limit', 'home']);
    assert.ok('error' in unknownLimit && unknownLimit.error.includes('the one it knows is --limit cwd'));
    const noAccount = parseArguments(['--cwd', '/w']);
    assert.ok('error' in noAccount && noAccount.error.includes('--account <name> is required'));
    for (const bad of [[], ['--cwd'], ['--account', 'a'], ['--account', '', '--cwd', '/w'], ['--cwd', '/w', '--x', 'y'],
        ['--account', 'a', '--cwd', '/w', '--effort', 'huge'], ['--account', 'a', '--cwd', '/w', '--resume', 'has space'],
        ['--account', 'a', '--cwd', '/w', '--setting-sources', 'policy'], ['--account', 'a', '--cwd', '/w', '--limit', 'home'],
        ['--account', 'a', '--cwd', '/w', '--limit']]) {
        assert.ok('error' in parseArguments(bad), bad.join(' '));
    }
});

void test('toolSummary is one line of what the tool acts on', () => {
    assert.equal(toolSummary('Bash', { command: 'ls\nsrc' }), 'ls src');
    assert.equal(toolSummary('Read', { file_path: '/a/b' }), '/a/b');
    assert.equal(toolSummary('X', {}), 'X');
    assert.equal(toolSummary('X', { n: 1 }), '{"n":1}');
    assert.equal(toolSummary('Bash', { command: 'x'.repeat(500) }).length, 200);
    assert.equal(toolSummary(kSecretToolName, { account: 'work', what: 'oauth-token', why: 'login expired' }),
        'work oauth-token: login expired');
    assert.equal(toolSummary(kSecretMcpToolName, { account: 'work', what: 'oauth-token', why: '' }),
        'work oauth-token');
});

// The tool lines nexus shows come from Claude's structured tool_use blocks (Driver.assistant writes a `tool` message
// with the block's name and this summary; nexus-server joins them as "<name>: <summary>"), never from the AI's prose.
// Each of Claude Code's tools, by the input field it is summarised from; a URL stays whole for the window's links.
void test('toolSummary for each of Claude Code\'s tools', () => {
    const url = 'https://github.com/google-antigravity/antigravity-cli/issues/1890';
    const cases: [string, Record<string, unknown>, string][] = [
        ['Bash', { command: 'cd build &&\n  ctest -L unit', description: 'Run tests' }, 'cd build &&   ctest -L unit'],
        ['Read', { file_path: '/w/src/view.cpp', offset: 10 }, '/w/src/view.cpp'],
        ['Edit', { file_path: '/w/a.cpp', old_string: 'a', new_string: 'b' }, '/w/a.cpp'],
        ['MultiEdit', { file_path: '/w/a.cpp', edits: [] }, '/w/a.cpp'],
        ['Write', { file_path: '/w/b.cpp', content: 'x' }, '/w/b.cpp'],
        ['NotebookEdit', { notebook_path: '/w/n.ipynb', new_source: 'x' }, '/w/n.ipynb'],
        ['Glob', { pattern: 'src/**/*.cpp', path: '/w' }, '/w'],
        ['Grep', { pattern: 'https?://', path: '/w/src' }, '/w/src'],
        ['LS', { path: '/w' }, '/w'],
        ['WebFetch', { url, prompt: 'What does it say?' }, url],
        ['WebSearch', { query: 'prax markdown autolinks' }, 'prax markdown autolinks'],
        ['Agent', { description: 'Find the link colour', prompt: 'Look', subagent_type: 'Explore' }, 'Find the link colour'],
        ['Task', { description: 'Find the link colour', prompt: 'Look' }, 'Find the link colour'],
        ['ToolSearch', { query: 'select:WebFetch', max_results: 1 }, 'select:WebFetch'],
        ['TodoWrite', { todos: [] }, '{"todos":[]}'],
        ['mcp__nexus__nexus_cairn', { action: 'search', query: 'links' }, 'links'],
    ];
    for (const [name, input, summary] of cases) {
        assert.equal(toolSummary(name, input), summary, name);
    }
    // A multi-line command is one line, each line break a space; its URL is kept as it is.
    assert.equal(toolSummary('Bash', { command: `curl -s \\\n${url}\n| head` }), `curl -s \\ ${url} | head`);
});

// The roadmap and reserve helpers for the two tests below: the packaged helper CI builds and names (NEXUS_TEST_ROADMAP,
// NEXUS_TEST_RESERVE; .github/workflows/ci.yml), or, where none is named (`npm run check` on a bench), a stand-in as
// sprint.test.ts has one: a script in a temporary directory that records its arguments and standard input beside it and
// prints its answer. Before, these two were skipped where no helper was named, and a skip is a failure.
async function toolHelper(prefix: string, packaged: string | undefined, answer: string):
        Promise<{dir: string; helper: string; standIn: boolean}> {
    const dir = await mkdtemp(join(tmpdir(), prefix));
    if (packaged) return {dir, helper: packaged, standIn: false};
    const helper = join(dir, 'helper');
    await writeFile(helper, `#!/bin/sh
here=$(dirname "$0")
printf '%s\\n' "$@" > "$here/argv"
cat > "$here/stdin"
echo '${answer}'
`);
    await chmod(helper, 0o755);
    return {dir, helper, standIn: true};
}

void test('roadmap discovery before hello uses the packaged helper announced before the first turn', async () => {
    const {host, driver} = await started();
    const start = host.harness.start;
    const mcp = secretMcpServer(start.askSecret, undefined, undefined, undefined, start.roadmap);
    const [clientSide, serverSide] = InMemoryTransport.createLinkedPair();
    const client = new Client({name: 'roadmap-test', version: '1'});
    const {dir, helper, standIn} = await toolHelper('nx-roadmap-', process.env['NEXUS_TEST_ROADMAP'], '(:id "t-example" :type :task)');
    await mcp.instance.connect(serverSide);
    await client.connect(clientSide);
    try {
        assert.ok((await client.listTools()).tools.some(t => t.name === 'nexus_roadmap'));
        const example = () => client.callTool({name: 'nexus_roadmap', arguments: {action: 'example'}});
        assert.equal((await example()).isError, true);
        driver.feed(line({kind: 'server', features: [], roadmap: helper}));
        const response = await example();
        assert.equal(response.isError, false);
        assert.match(JSON.stringify(response.content), /:task/);
        if (standIn) {
            assert.deepEqual((await readFile(join(dir, 'argv'), 'utf8')).trim().split('\n'), ['mcp-call']);
            assert.deepEqual(JSON.parse(await readFile(join(dir, 'stdin'), 'utf8')), {action: 'example'});
        }
    } finally {
        await client.close();
        await mcp.instance.close();
        await rm(dir, {recursive: true, force: true});
    }
});

void test('reserve uses the session context announced after MCP discovery', async () => {
    const {host, driver} = await started();
    const start = host.harness.start;
    const mcp = secretMcpServer(start.askSecret, undefined, undefined, undefined, undefined, undefined, start.reserve);
    const [a, b] = InMemoryTransport.createLinkedPair();
    const client = new Client({name: 'reserve-test', version: '1'});
    const {dir, helper, standIn} = await toolHelper('nx-reserve-', process.env['NEXUS_TEST_RESERVE'], '{"your_lease": 1}');
    try {
        await mcp.instance.connect(b);
        await client.connect(a);
        assert.ok((await client.listTools()).tools.some(t => t.name === 'nexus_reserve'));
        const acquire = () => client.callTool({name: 'nexus_reserve', arguments: {action: 'acquire'}});
        assert.equal((await acquire()).isError, true);
        const store = join(dir, 'pool', '1');
        driver.feed(line({kind: 'server', features: [], reserve: helper, reserveContext: store}));
        const response = await acquire();
        assert.equal(response.isError, false);
        assert.match(JSON.stringify(response.content), /your_lease/);
        if (standIn) {
            assert.deepEqual((await readFile(join(dir, 'argv'), 'utf8')).trim().split('\n'), ['mcp-call', store]);
            assert.deepEqual(JSON.parse(await readFile(join(dir, 'stdin'), 'utf8')), {action: 'acquire'});
        }
    } finally {
        await client.close();
        await mcp.instance.close();
        await rm(dir, {recursive: true, force: true});
    }
});

void test('native peer send through the SDK MCP server correlates the server receipt', async () => {
    const {host, driver} = await started();
    driver.feed(line({kind: 'server', features: ['native-bus']}));
    const start = host.harness.start;
    const mcp = secretMcpServer(start.askSecret, undefined, start.sendMail);
    const [clientSide, serverSide] = InMemoryTransport.createLinkedPair();
    await mcp.instance.connect(serverSide);
    const client = new Client({name: 'bus-test', version: '1'});
    await client.connect(clientSide);
    try {
        assert.ok((await client.listTools()).tools.some(t => t.name === 'nexus_bus_send'));
        driver.feed(line({kind: 'send', turn: 1, prompt: 'Please ask Emma'}));
        await settle();
        const args = {to: 'emma', subject: 'Review', body: 'Ready?'};
        const response = client.callTool({name: 'nexus_bus_send', arguments: args});
        await settle();
        const sent = host.take().find(m => m.kind === 'bus-send');
        assert.ok(sent);
        assert.deepEqual(sent, {kind: 'bus-send', turn: 1, nonce: sent.nonce, ...args});
        const receipt = 'nx-1-' + sent.nonce;
        driver.feed(line({kind: 'bus-result', nonce: sent.nonce, receipt, error: ''}));
        assert.deepEqual((await response).content, [{type: 'text', text: receipt}]);
    } finally {
        await client.close();
        await mcp.instance.close();
    }
});

const kPeer = {to: 'emma', subject: 'Review', body: 'Ready?'};

/** The harness's nexus_bus_send, as its in-process MCP server calls it. */
function mail(start: HarnessStart): NativeSend {
    const send = start.sendMail;
    assert.ok(send);
    return send;
}

void test('nexus_bus_send from a turn the harness began itself, with no nexus turn open, sends as the last turn', async () => {
    const {host, driver} = await started();
    driver.feed(line({kind: 'server', features: ['native-bus']}));
    driver.feed(line({kind: 'send', turn: 1, prompt: 'start a background agent'}));
    await settle();
    host.harness.emit(result(S));
    await settle();
    assert.ok(host.take().some(m => m.kind === 'done' && m.turn === 1));
    // The background agent finishes: Claude starts a turn of its own to deliver it, and the AI replies to a peer.
    const sendMail = mail(host.harness.start);
    const reply = sendMail(kPeer);
    const sent = host.take().find(m => m.kind === 'bus-send');
    assert.ok(sent?.kind === 'bus-send');
    assert.deepEqual(sent, {kind: 'bus-send', turn: 1, nonce: sent.nonce, ...kPeer});
    driver.feed(line({kind: 'bus-result', nonce: sent.nonce, receipt: 'nx-1-' + sent.nonce, error: ''}));
    assert.equal((await reply).receipt, 'nx-1-' + sent.nonce);
    host.harness.emit(result(S));
    await settle();
    // Its end wakes the AI (docs/driver-protocol.md, "Waking the AI"), and the next send carries it.
    assert.deepEqual(host.take().map(m => m.kind), ['wake']);
    // A send still waiting when the next Nexus turn ends is not cancelled by that end: the server answers it.
    const waiting = sendMail(kPeer);
    const second = host.take().find(m => m.kind === 'bus-send');
    assert.ok(second?.kind === 'bus-send');
    driver.feed(line({kind: 'send', turn: 3, prompt: 'next'}));
    await settle();
    host.harness.emit(result(S));
    await settle();
    host.take();
    driver.feed(line({kind: 'bus-result', nonce: second.nonce, receipt: 'nx-1-' + second.nonce, error: ''}));
    assert.equal((await waiting).receipt, 'nx-1-' + second.nonce);
    // Once a later turn has been sent, a send names it.
    const later = sendMail(kPeer);
    const third = host.take().find(m => m.kind === 'bus-send');
    assert.ok(third?.kind === 'bus-send' && third.turn === 3);
    driver.feed(line({kind: 'bus-result', nonce: third.nonce, receipt: '', error: 'refused'}));
    assert.equal((await later).error, 'refused');
});

// Rough edge re-3a0bfffc: a background child of an AI whose turn has ended called nexus_bus_status board, and every
// call failed "Send from an active turn". A bus query goes as a bus-send does: from the last turn the server sent, open
// or not; never before the first. Plant: the old open-turn check, and the query after the done is refused.
void test('nexus_bus_status from a background child after the turn has ended asks as the last turn', async () => {
    const {host, driver} = await started();
    driver.feed(line({kind: 'server', features: ['native-bus', 'bus-status']}));
    const query = host.harness.start.queryBus;
    assert.ok(query);
    assert.ok((await query({action: 'board'})).error !== '', 'no query before the first prompt');
    driver.feed(line({kind: 'send', turn: 1, prompt: 'start a background agent'}));
    await settle();
    host.harness.emit(result(S));
    await settle();
    assert.ok(host.take().some(m => m.kind === 'done' && m.turn === 1));
    const asked = query({action: 'board take', id: 'nb-7'});
    const sent = host.take().find(m => m.kind === 'bus-query');
    assert.ok(sent?.kind === 'bus-query');
    assert.deepEqual(sent, {kind: 'bus-query', turn: 1, nonce: sent.nonce, action: 'board take', id: 'nb-7'});
    driver.feed(line({kind: 'bus-result', nonce: sent.nonce, receipt: 'Took nb-7 off the board.', error: ''}));
    const answer = await asked;
    assert.deepEqual([answer.receipt, answer.error], ['Took nb-7 off the board.', '']);
});

void test('nexus_bus_send with every goes to a server that repeats timed messages, and only to one (docs/notes.md, "Timers")', async () => {
    const timer = {...kPeer, to: 'ada', at: '2026-12-05T08:00Z', every: '1d', key: 'standup'};
    // A server that does not name repeat-wakes would hold every's first time as one wake and drop the repeat: refused
    // here, with what to do, and nothing sent.
    const old = await started();
    old.driver.feed(line({kind: 'server', features: ['native-bus', 'bus-status']}));
    old.driver.feed(line({kind: 'send', turn: 1, prompt: 'set a daily timer'}));
    await settle();
    old.host.take();
    assert.match((await mail(old.host.harness.start)(timer)).error, /does not repeat timed messages \(every\): update nexus/u);
    assert.ok(!old.host.take().some(m => m.kind === 'bus-send'));

    const {host, driver} = await started();
    driver.feed(line({kind: 'server', features: ['native-bus', 'bus-status', 'repeat-wakes']}));
    driver.feed(line({kind: 'send', turn: 1, prompt: 'set a daily timer'}));
    await settle();
    host.take();
    const answer = mail(host.harness.start)(timer);
    const sent = host.take().find(m => m.kind === 'bus-send');
    assert.ok(sent?.kind === 'bus-send');
    assert.deepEqual(sent, {kind: 'bus-send', turn: 1, nonce: sent.nonce, ...timer});
    driver.feed(line({kind: 'bus-result', nonce: sent.nonce, receipt: 'Scheduled timer nw-1', error: ''}));
    assert.equal((await answer).receipt, 'Scheduled timer nw-1');
});

void test('nexus_bus_send is refused before any turn, without native-bus, while stopping, from a replaced harness, and after the end', async () => {
    const refusedLocally = async (send: Promise<{receipt: string; error: string}>, host: TestHost, why: RegExp) => {
        const r = await send;
        assert.equal(r.receipt, '');
        assert.match(r.error, why);
        assert.ok(!host.take().some(m => m.kind === 'bus-send'));
    };
    const live = /live nexus session/;

    // Before the server has sent a turn: nothing to send as.
    const first = await started();
    first.driver.feed(line({kind: 'server', features: ['native-bus']}));
    await refusedLocally(mail(first.host.harness.start)(kPeer), first.host, live);

    // A server that did not echo native-bus.
    const older = await started();
    older.driver.feed(line({kind: 'server', features: []}));
    older.driver.feed(line({kind: 'send', turn: 1, prompt: 'a'}));
    await settle();
    await refusedLocally(mail(older.host.harness.start)(kPeer), older.host, /native messaging/);

    // The person stopped the open turn: no send while it is being stopped, and none is kept for later.
    const stopping = await started();
    stopping.driver.feed(line({kind: 'server', features: ['native-bus']}));
    stopping.driver.feed(line({kind: 'send', turn: 1, prompt: 'a'}));
    await settle();
    stopping.driver.feed(line({kind: 'stop', turn: 1}));
    await settle();
    await refusedLocally(mail(stopping.host.harness.start)(kPeer), stopping.host, /not while it is being stopped/);
    stopping.host.harness.emit(result(S));
    await settle();
    assert.ok(stopping.host.take().some(m => m.kind === 'done' && m.outcome === 'stopped'));

    // A harness replaced (its --resume id lost): a send waiting on the old one is answered, and the old one's tool
    // can no longer send; the new harness's can.
    const lost = new TestHost();
    const lostDriver = new Driver(lost, {account: 'main', cwd: '/work', resume: 'gone-bus', settingSources: []});
    lostDriver.start();
    await settle();
    lost.take();
    lostDriver.feed(line({kind: 'server', features: ['native-bus']}));
    lostDriver.feed(line({kind: 'send', turn: 1, prompt: 'a'}));
    await settle();
    const old = lost.harness;
    const inFlight = mail(old.start)(kPeer);
    assert.ok(lost.take().some(m => m.kind === 'bus-send'));
    old.finish(new Error('Claude Code returned an error result: No conversation found with session ID: gone-bus'));
    assert.match((await inFlight).error, /started again/);
    await settle();
    assert.notEqual(lost.harness, old);
    await refusedLocally(mail(old.start)(kPeer), lost, /has ended/);
    const fresh = mail(lost.harness.start)(kPeer);
    const sent = lost.take().find(m => m.kind === 'bus-send');
    assert.ok(sent?.kind === 'bus-send' && sent.turn === 1);
    lostDriver.feed(line({kind: 'bus-result', nonce: sent.nonce, receipt: 'nx-1-' + sent.nonce, error: ''}));
    assert.equal((await fresh).receipt, 'nx-1-' + sent.nonce);
    lost.harness.emit(result('session-1'));
    await settle();

    // The end of input: a send waiting is answered, and no later one is written.
    const ending = await started();
    ending.driver.feed(line({kind: 'server', features: ['native-bus']}));
    ending.driver.feed(line({kind: 'send', turn: 1, prompt: 'a'}));
    await settle();
    ending.host.harness.emit(result(S));
    await settle();
    const pending = mail(ending.host.harness.start)(kPeer);
    assert.ok(ending.host.take().some(m => m.kind === 'bus-send'));
    ending.driver.end();
    assert.match((await pending).error, /driver ended/);
    await refusedLocally(mail(ending.host.harness.start)(kPeer), ending.host, /has ended/);
});

void test('nexus_ask_secret over the SDK MCP server: writes ask-secret after server secrets, returns stored or refused', async () => {
    const { host, driver } = await started();
    driver.feed(line({ kind: 'server', features: ['secrets'] }));
    const mcp = secretMcpServer(host.harness.start.askSecret);
    const [clientSide, serverSide] = InMemoryTransport.createLinkedPair();
    await mcp.instance.connect(serverSide);
    const client = new Client({ name: 'test', version: '1.0.0' });
    await client.connect(clientSide);
    try {
        const listed = await client.listTools();
        assert.deepEqual(listed.tools.map((t) => t.name), [kSecretToolName]);
        const spec = listed.tools[0];
        assert.ok(spec !== undefined);
        assert.deepEqual(spec.inputSchema.required, ['account', 'what', 'why']);
        assert.equal(spec._meta?.['anthropic/alwaysLoad'], true);

        driver.feed(line({ kind: 'send', turn: 1, prompt: 'sign in' }));
        await settle();
        const call1 = client.callTool({
            name: kSecretToolName,
            arguments: { account: 'work', what: 'oauth-token', why: 'the login expired' },
        });
        await settle();
        assert.deepEqual(host.take(), [
            { kind: 'ask-secret', ask: 1, account: 'work', what: 'oauth-token', why: 'the login expired' },
        ]);
        driver.feed(line({ kind: 'secret', ask: 1, outcome: 'stored', reason: 'unconfirmed' }));
        const got1 = await call1;
        assert.deepEqual(got1.content, [{ type: 'text', text: 'stored' }]);
        assert.equal(got1.isError, undefined);
        host.harness.emit(result(S));
        await settle();
        assert.deepEqual(host.take().map((m) => m.kind), ['done']);

        driver.feed(line({ kind: 'send', turn: 2, prompt: 'again' }));
        await settle();
        const call2 = client.callTool({
            name: kSecretToolName,
            arguments: { account: 'work', what: 'oauth-token', why: '' },
        });
        await settle();
        assert.deepEqual(host.take(), [
            { kind: 'ask-secret', ask: 2, account: 'work', what: 'oauth-token', why: '' },
        ]);
        driver.feed(line({ kind: 'secret', ask: 2, outcome: 'refused', reason: 'timeout' }));
        const got2 = await call2;
        assert.deepEqual(got2.content, [{ type: 'text', text: 'refused: timeout' }]);
        host.harness.emit(result(S));
        await settle();

        const scan = new LeakScan('ZxCvBnMqWeRtYuIoPaSdFgHjKl', 'work');
        for (const m of host.out) {
            assert.equal(scan.find(JSON.stringify(m)), '');
        }
        for (const l of host.logs) {
            assert.equal(scan.find(l), '');
        }
    } finally {
        await client.close();
        await mcp.instance.close();
    }
});

// The RPC driver runs every case for each of its harnesses in test_secret_tool.py.
void test('nexus_ask_secret agrees with the shared dialog cases', async () => {
    interface DialogCase {
        name: string;
        request: {account: string; what: string; why: string};
        scenario?: 'no-client' | 'busy' | 'turn-end';
        reply?: {outcome: 'stored' | 'refused'; reason?: string; extra?: string};
        result: string;
    }
    const path = new URL('../../../../../tests/driver/ask_secret_cases.json', import.meta.url);
    const { cases } = JSON.parse(readFileSync(path, 'utf8')) as {cases: DialogCase[]};
    assert.ok(cases.length > 0);
    for (const c of cases) {
        const { host, driver } = await started();
        driver.feed(line({ kind: 'server', features: c.scenario === 'no-client' ? [] : ['secrets'] }));
        driver.feed(line({ kind: 'send', turn: 1, prompt: 'ask' }));
        await settle();
        const { account, what, why } = c.request;
        const pending = host.harness.start.askSecret(account, what, why);
        await settle();
        const expected = c.reply || c.scenario === 'turn-end' ? [{ kind: 'ask-secret', ask: 1, ...c.request }] : [];
        assert.deepEqual(host.take(), expected, c.name);
        let answer: string;
        if (c.scenario === 'busy') {
            answer = await host.harness.start.askSecret(account, what, why);
            driver.feed(line({ kind: 'secret', ask: 1, ...c.reply }));
            assert.equal(await pending, 'stored', c.name);
        } else {
            if (c.scenario === 'turn-end') {
                host.harness.emit(result(S));
                await settle();
            } else if (c.reply) {
                driver.feed(line({ kind: 'secret', ask: 1, ...c.reply }));
            }
            answer = await pending;
        }
        assert.equal(answer, c.result, c.name);
        if (c.scenario !== 'turn-end') host.harness.emit(result(S));
        await settle();
        const output = host.take();
        assert.deepEqual(output.map((m) => m.kind), ['done'], c.name);
        if (c.reply?.extra) assert.ok(!JSON.stringify([answer, output, host.logs]).includes(c.reply.extra), c.name);
    }
});

void test('nexus_ask_secret without a server line naming secrets answers refused: no-client without writing ask-secret', async () => {
    const { host, driver } = await started();
    driver.feed(line({ kind: 'send', turn: 1, prompt: 'ask' }));
    await settle();
    assert.equal(await host.harness.start.askSecret('work', 'oauth-token', 'expired'), 'refused: no-client');
    assert.deepEqual(host.take(), []);
    host.harness.emit(result(S));
    await settle();

    // A server line that does not name "secrets" leaves asks refused locally too.
    const other = await started();
    other.driver.feed(line({ kind: 'server', features: ['later'] }));
    other.driver.feed(line({ kind: 'send', turn: 1, prompt: 'ask' }));
    await settle();
    assert.equal(await other.host.harness.start.askSecret('work', 'oauth-token', 'expired'), 'refused: no-client');
    assert.deepEqual(other.host.take(), []);
    other.host.harness.emit(result(S));
    await settle();
});

void test('a second concurrent nexus_ask_secret is refused busy locally while the first stays open', async () => {
    const { host, driver } = await started();
    driver.feed(line({ kind: 'server', features: ['secrets'] }));
    driver.feed(line({ kind: 'send', turn: 1, prompt: 'ask' }));
    await settle();
    const first = host.harness.start.askSecret('work', 'oauth-token', 'first');
    await settle();
    assert.equal(await host.harness.start.askSecret('work', 'oauth-token', 'second'), 'refused: busy');
    assert.deepEqual(host.take(), [
        { kind: 'ask-secret', ask: 1, account: 'work', what: 'oauth-token', why: 'first' },
    ]);
    driver.feed(line({ kind: 'secret', ask: 1, outcome: 'stored' }));
    assert.equal(await first, 'stored');
    host.harness.emit(result(S));
    await settle();
});

void test('stopping a turn cancels its open ask at once, and a late secret answer from that ask is skipped', async () => {
    const { host, driver } = await started();
    driver.feed(line({ kind: 'server', features: ['secrets'] }));
    driver.feed(line({ kind: 'send', turn: 1, prompt: 'one' }));
    await settle();
    const ask1 = host.harness.start.askSecret('work', 'oauth-token', 'expired');
    await settle();
    assert.deepEqual(host.take(), [
        { kind: 'ask-secret', ask: 1, account: 'work', what: 'oauth-token', why: 'expired' },
    ]);
    driver.feed(line({ kind: 'stop', turn: 1 }));
    assert.equal(await ask1, 'refused: cancelled');
    assert.equal(await host.harness.start.askSecret('work', 'oauth-token', 'while stopping'), 'refused: cancelled');
    host.harness.emit(result(S, { subtype: 'error_during_execution' }));
    await settle();
    assert.deepEqual(host.take().map((m) => m.kind), ['done']);

    // Turn 2 asks; the server's late answer to ask 1 arrives first and must not settle ask 2.
    driver.feed(line({ kind: 'send', turn: 2, prompt: 'two' }));
    await settle();
    let settled2: string | undefined;
    const ask2 = host.harness.start.askSecret('work', 'oauth-token', 'again').then((v) => { settled2 = v; return v; });
    await settle();
    assert.deepEqual(host.take(), [
        { kind: 'ask-secret', ask: 2, account: 'work', what: 'oauth-token', why: 'again' },
    ]);
    driver.feed(line({ kind: 'secret', ask: 1, outcome: 'stored' }));
    driver.feed(line({ kind: 'secret', ask: 99, outcome: 'stored' }));
    await settle();
    assert.equal(settled2, undefined);
    driver.feed(line({ kind: 'secret', ask: 2, outcome: 'refused', reason: 'no-client' }));
    assert.equal(await ask2, 'refused: no-client');
    host.harness.emit(result(S));
    await settle();
});

void test('a lost --resume id, a credential refusal, a crash or EOF cancels an open secret ask', async () => {
    // Lost --resume id while an ask is open: cancelled on the old harness, and the new harness can ask cleanly.
    const lostHost = new TestHost();
    const lostDriver = new Driver(lostHost, { account: 'main', cwd: '/work', resume: 'gone-ask', settingSources: [] });
    lostDriver.start();
    await settle();
    lostHost.take();
    lostDriver.feed(line({ kind: 'server', features: ['secrets'] }));
    lostDriver.feed(line({ kind: 'send', turn: 1, prompt: 'ask' }));
    await settle();
    const oldHarness = lostHost.harness;
    const lostAsk = oldHarness.start.askSecret('work', 'oauth-token', 'expired');
    await settle();
    oldHarness.finish(new Error('Claude Code returned an error result: No conversation found with session ID: gone-ask'));
    assert.equal(await lostAsk, 'refused: cancelled');
    await settle();
    // Stale call on the replaced harness does nothing.
    assert.equal(await oldHarness.start.askSecret('work', 'oauth-token', 'stale'), 'refused: cancelled');
    const freshAsk = lostHost.harness.start.askSecret('work', 'oauth-token', 'fresh');
    await settle();
    lostDriver.feed(line({ kind: 'secret', ask: 2, outcome: 'stored' }));
    assert.equal(await freshAsk, 'stored');
    lostHost.harness.emit(result('session-1'));
    await settle();

    // API-key refusal mid-ask.
    const over = await started();
    over.driver.feed(line({ kind: 'server', features: ['secrets'] }));
    over.driver.feed(line({ kind: 'send', turn: 1, prompt: 'ask' }));
    await settle();
    const overAsk = over.host.harness.start.askSecret('work', 'oauth-token', 'expired');
    over.host.harness.emit(init(S, 'apiKeyHelper'));
    assert.equal(await overAsk, 'refused: cancelled');

    // EOF mid-ask.
    const eof = await started();
    eof.driver.feed(line({ kind: 'server', features: ['secrets'] }));
    eof.driver.feed(line({ kind: 'send', turn: 1, prompt: 'ask' }));
    await settle();
    const eofAsk = eof.host.harness.start.askSecret('work', 'oauth-token', 'expired');
    eof.driver.end();
    assert.equal(await eofAsk, 'refused: cancelled');
});

void test('invalid nexus_ask_secret arguments are refused locally without writing a malformed ask-secret line', async () => {
    const { host, driver } = await started();
    driver.feed(line({ kind: 'server', features: ['secrets'] }));
    // Outside a turn: cancelled locally.
    assert.equal(await host.harness.start.askSecret('work', 'oauth-token', 'before send'), 'refused: cancelled');
    driver.feed(line({ kind: 'send', turn: 1, prompt: 'ask' }));
    await settle();
    const badCalls: [string, string, string][] = [
        ['', 'oauth-token', 'ok'],
        ['-flag', 'oauth-token', 'ok'],
        ['.dot', 'oauth-token', 'ok'],
        ['a/b', 'oauth-token', 'ok'],
        ['x'.repeat(65), 'oauth-token', 'ok'],
        ['work', '', 'ok'],
        ['work', '../oauth-token', 'ok'],
        ['work', 'oauth-token', 'two\nlines'],
        ['work', 'oauth-token', '\u202ereversed'],
        ['work', 'oauth-token', 'a'.repeat(201)],
    ];
    for (const [account, what, why] of badCalls) {
        const answer = await host.harness.start.askSecret(account, what, why);
        assert.match(answer, /^refused: malformed/, `${account} ${what} ${why}`);
    }
    assert.deepEqual(host.take(), []);
    assert.equal(host.exitCode, undefined);
    host.harness.emit(result(S));
    await settle();
});

void test('a malformed, duplicate or late server line, or a malformed secret line, is refused with exit 3', async () => {
    for (const bytes of [
        line({ kind: 'server' }),
        line({ kind: 'secret', ask: 1, outcome: 'refused' }),
    ]) {
        const host = await refusedLine(bytes);
        assert.equal(errorOf(host.take()).code, 'protocol');
        assert.equal(host.exitCode, 3);
    }
    const dup = await started();
    dup.host.untraced = 'a line the driver refuses';
    dup.driver.feed(line({ kind: 'server', features: ['secrets'] }));
    dup.driver.feed(line({ kind: 'server', features: ['secrets'] }));
    await settle();
    assert.equal(errorOf(dup.host.take()).code, 'protocol');
    assert.equal(dup.host.exitCode, 3);

    const late = await started();
    late.host.untraced = 'a line the driver refuses';
    late.driver.feed(line({ kind: 'send', turn: 1, prompt: 'a' }));
    late.driver.feed(line({ kind: 'server', features: ['secrets'] }));
    await settle();
    assert.equal(errorOf(late.host.take()).code, 'protocol');
    assert.equal(late.host.exitCode, 3);
});

void test('a bus subject is one line, with no control characters, in both send tools', async () => {
    const sent: unknown[] = [];
    const send: NativeSend = args => { sent.push(args); return Promise.resolve({receipt: '', error: ''}); };
    for (const t of [nativeBusTool(send), busSendTool('ada@127.0.0.1:6379')]) {
        const schema = t.inputSchema as unknown as Record<string, {safeParse(v: unknown): {success: boolean}}>;
        for (const subject of ['Review', 'Re: the build \u2014 ok', 'x'.repeat(4096)])
            assert.ok(schema['subject']?.safeParse(subject).success, subject);
        for (const subject of ['two\nlines', 'a\rb', 'tab\there', 'bell\u0007', 'del\u007f', 'c1\u0085', '', 'x'.repeat(4097)])
            assert.ok(!schema['subject']?.safeParse(subject).success, JSON.stringify(subject));
        // The line and paragraph separators: refused by the tool itself, before anything is sent (src/bus-sender.ts).
        for (const subject of ['ls\u2028', 'ps\u2029'])
            assert.ok((await t.handler({to: 'ada', subject, body: 'b'}, {})).isError, JSON.stringify(subject));
    }
    assert.deepEqual(sent, []);
});

void test('a reply to a nova-bus id goes back over the nova-bus, or natively with the id in the text', async () => {
    const sent: unknown[] = [];
    const send: NativeSend = args => { sent.push(args); return Promise.resolve({receipt: 'nx-1-' + 'a'.repeat(32), error: ''}); };
    const legacyCalls: unknown[] = [];
    const legacy = {handler: (args: unknown) => {
        legacyCalls.push(args);
        return Promise.resolve({content: [{type: 'text' as const, text: 'rowan 1796003958800-0'}]});
    }} as unknown as ReturnType<typeof busSendTool>;
    const reply = {to: 'rowan', subject: 'Re: check', body: 'All pass.', reply_to: '1796003958742-0'};
    const schema = nativeBusTool(send).inputSchema as unknown as Record<string, {safeParse(v: unknown): {success: boolean}}>;
    assert.ok(schema['reply_to']?.safeParse('1796003958742-0').success);
    // The recipient: an AI of this Nexus, also as nexus/<name>, or an AI outside Nexus (names through 128 bytes); no
    // other name holds '/'.
    for (const to of ['rowan', 'nexus/rowan', 'a'.repeat(128), 'nexus/' + 'a'.repeat(128)])
        assert.ok(schema['to']?.safeParse(to).success, to);
    for (const to of ['a/b', 'nexus/', 'nexus/a/b', '/rowan', 'rowan/', 'a'.repeat(129), '-rowan', ''])
        assert.ok(!schema['to']?.safeParse(to).success, to);
    assert.match(nativeBusTool(send).description, /an AI outside nexus in your message bus roster/u);

    const over = await nativeBusTool(send, legacy, () => true).handler(reply, {});
    assert.deepEqual(legacyCalls, [reply]);
    assert.deepEqual(sent, []);
    assert.deepEqual(over.content, [{type: 'text', text: 'rowan 1796003958800-0'}]);

    await nativeBusTool(send).handler(reply, {});
    assert.deepEqual(sent, [{to: 'rowan', subject: 'Re: check', body: 'In reply to message bus id 1796003958742-0\n\nAll pass.'}]);

    sent.length = 0;
    const native = {...kPeer, reply_to: 'nx-2-' + 'b'.repeat(32)};
    await nativeBusTool(send, legacy, () => true).handler(native, {});
    assert.deepEqual(sent, [native]);
    assert.equal(legacyCalls.length, 1);
});

void test('transient legacy bus-send failures report sanitized diagnostics instead of blaming presence', () => {
    const diag = busSendFailureText(1, null, 'secret=abc\nnova-bus send: redis connection refused\n');
    assert.match(diag, /nova-bus send: redis connection refused/);
    assert.ok(!diag.includes('abc'));
    assert.match(busSendFailureText(null, 'SIGTERM', ''), /stopped by SIGTERM/);
    assert.match(busSendFailureText(2, null, 'noise\n'), /transient failure/);
});

void test('nexus_bus_status delivery asks where a sent message is, by the id its send receipt gave', async () => {
    const asked: string[] = [];
    const status = nativeBusStatus(q => {
        asked.push(q.action);
        return Promise.resolve({receipt: 'DELIVERED at 2025-12-01T12:03:11Z: bo was given it in a turn.', error: ''});
    });
    const schema = status.inputSchema as unknown as Record<string, {safeParse(v: unknown): {success: boolean}} | undefined>;
    assert.ok(schema['action']?.safeParse('delivery').success);
    const idSchema = schema['id'];
    assert.ok(idSchema?.safeParse('nx-3-' + 'a'.repeat(32)).success);
    for (const id of ['1796003958742-0', 'nx-3-' + 'a'.repeat(32) + ' who', 'nx-0-' + 'a'.repeat(32)])
        assert.equal(idSchema.safeParse(id).success, false, id);
    const sent = 'nx-3-' + 'a'.repeat(32);
    const answer = await status.handler({action: 'delivery', id: sent}, {});
    assert.deepEqual(asked, ['delivery ' + sent]);
    assert.deepEqual(answer.content, [{type: 'text', text: 'DELIVERED at 2025-12-01T12:03:11Z: bo was given it in a turn.'}]);
    assert.ok(!answer.isError);
    assert.ok((await status.handler({action: 'delivery', id: undefined}, {})).isError);
    assert.ok((await status.handler({action: 'who', id: sent}, {})).isError);
    assert.deepEqual(asked, ['delivery ' + sent]);
});

void test('nexus_bus_status who takes a friend\'s name, and status sets what friends read', async () => {
    const asked: string[] = [];
    const status = nativeBusStatus(q => {
        asked.push(q.action);
        return Promise.resolve({receipt: 'ok', error: ''});
    });
    const none = {id: undefined, name: undefined, text: undefined, taking: undefined, on: undefined, off: undefined, to: undefined, attach: undefined};
    assert.ok(!(await status.handler({...none, action: 'who', name: 'ada'}, {})).isError);
    assert.ok(!(await status.handler({...none, action: 'status', text: 'Fixing the CI'}, {})).isError);
    assert.ok(!(await status.handler({...none, action: 'status', taking: 'busy'}, {})).isError);
    // Both in one call (rough edge 14), each checked as it is alone.
    assert.ok(!(await status.handler({...none, action: 'status', text: 'Reviewing PRs', taking: 'open'}, {})).isError);
    assert.deepEqual(asked, ['who ada', 'status text Fixing the CI', 'status busy', 'status open text Reviewing PRs']);
    for (const bad of [{...none, action: 'pending', name: 'ada'}, {...none, action: 'status'},
        {...none, action: 'status', text: ' ', taking: 'open'}, {...none, action: 'who', text: 'x'},
        {...none, action: 'who', taking: 'open'}] as const)
        assert.ok((await status.handler(bad, {})).isError, JSON.stringify(bad));
    assert.equal(asked.length, 4);
    assert.ok(status.description.includes('pips'));
});

void test('nexus_bus_status start takes the name of the AI to start again (rough edge re-8ef092a8)', async () => {
    const asked: string[] = [];
    const status = nativeBusStatus(q => {
        asked.push(q.action);
        return Promise.resolve({receipt: 'ok', error: ''});
    });
    const none = {id: undefined, name: undefined, text: undefined, taking: undefined, on: undefined, off: undefined, to: undefined, attach: undefined};
    assert.ok(!(await status.handler({...none, action: 'start', name: 'stella'}, {})).isError);
    assert.deepEqual(asked, ['start stella']);
    for (const bad of [{...none, action: 'start'}, {...none, action: 'start', name: 'a b'},
        {...none, action: 'start', name: 'stella', text: 'x'}, {...none, action: 'start', id: 'nx-3-' + 'a'.repeat(32)}] as const)
        assert.ok((await status.handler(bad, {})).isError, JSON.stringify(bad));
    assert.equal(asked.length, 1);
    assert.ok(status.description.includes('Action start'));
});

void test('nexus_bus_status restart takes the name of the AI to restart (rough edge re-f0f12c10)', async () => {
    const asked: string[] = [];
    const status = nativeBusStatus(q => {
        asked.push(q.action);
        return Promise.resolve({receipt: 'ok', error: ''});
    });
    const none = {id: undefined, name: undefined, text: undefined, taking: undefined, on: undefined, off: undefined, to: undefined, attach: undefined};
    assert.ok(!(await status.handler({...none, action: 'restart', name: 'aurora'}, {})).isError);
    assert.deepEqual(asked, ['restart aurora']);
    for (const bad of [{...none, action: 'restart'}, {...none, action: 'restart', name: 'a b'},
        {...none, action: 'restart', name: 'aurora', text: 'x'}, {...none, action: 'restart', id: 'nx-3-' + 'a'.repeat(32)}] as const)
        assert.ok((await status.handler(bad, {})).isError, JSON.stringify(bad));
    assert.equal(asked.length, 1);
    assert.ok(status.description.includes('restart, with name, restarts a stalled or wedged AI'));
    assert.ok(status.description.includes('stalled'));
});

void test('nexus_bus_status notify shows the kinds friends push, and turns them on or off', async () => {
    const asked: string[] = [];
    const status = nativeBusStatus(q => {
        asked.push(q.action);
        return Promise.resolve({receipt: 'ok', error: ''});
    });
    const none = {id: undefined, name: undefined, text: undefined, taking: undefined, on: undefined, off: undefined, to: undefined, attach: undefined};
    assert.ok(!(await status.handler({...none, action: 'notify'}, {})).isError);
    assert.ok(!(await status.handler({...none, action: 'notify', off: 'turn-ended,model'}, {})).isError);
    assert.ok(!(await status.handler({...none, action: 'notify', on: 'ai-added'}, {})).isError);
    assert.deepEqual(asked, ['notify', 'notify off turn-ended,model', 'notify on ai-added']);
    for (const bad of [{...none, action: 'notify', on: 'a', off: 'b'}, {...none, action: 'who', off: 'turn-ended'},
        {...none, action: 'notify', name: 'ada'}] as const)
        assert.ok((await status.handler(bad, {})).isError, JSON.stringify(bad));
    assert.equal(asked.length, 3);
    assert.ok(status.description.includes('notify'));
});

void test('nexus_own and nexus_duty ask the server, as the last turn, once it keeps a ledger (docs/coming-back.md)', async () => {
    // A server that keeps no ledger: refused here, with what to do, and nothing written.
    const old = await started();
    old.driver.feed(line({kind: 'server', features: ['native-bus']}));
    old.driver.feed(line({kind: 'send', turn: 1, prompt: 'start a benchmark'}));
    await settle();
    const oldAsk = old.host.harness.start.ledger;
    assert.ok(oldAsk);
    assert.match((await oldAsk({action: 'list'})).error, /keeps no ledger/u);
    assert.ok(!old.host.take().some(m => m.kind === 'ledger'));

    const {host, driver} = await started();
    driver.feed(line({kind: 'server', features: ['native-bus', 'ledger']}));
    driver.feed(line({kind: 'send', turn: 1, prompt: 'start a benchmark'}));
    await settle();
    const ask = host.harness.start.ledger;
    assert.ok(ask);
    const sweep = host.take().find(m => m.kind === 'ledger');
    assert.ok(sweep?.kind === 'ledger' && sweep.action === 'list');
    driver.feed(line({kind: 'bus-result', nonce: sweep.nonce, receipt: '', error: ''}));
    const declared = ask({action: 'declare', what: 'bench on macbook', until: '+2h', how_to_stop: 'pkill bench'});
    const sent = host.take().find(m => m.kind === 'ledger');
    assert.ok(sent?.kind === 'ledger');
    assert.deepEqual(sent, {kind: 'ledger', turn: 1, nonce: sent.nonce, action: 'declare', what: 'bench on macbook',
        until: '+2h', how_to_stop: 'pkill bench'});
    driver.feed(line({kind: 'bus-result', nonce: sent.nonce, receipt: 'Declared own-1: bench on macbook.', error: ''}));
    assert.equal((await declared).receipt, 'Declared own-1: bench on macbook.');
    const duty = ask({action: 'duty', state: 'off', note: 'reading'});
    const second = host.take().find(m => m.kind === 'ledger');
    assert.ok(second?.kind === 'ledger');
    assert.deepEqual(second, {kind: 'ledger', turn: 1, nonce: second.nonce, action: 'duty', state: 'off', note: 'reading'});
    // Answered, so no ask is left waiting on the driver's 30-second delivery timer: one left open holds node --test past
    // the trace check's cap (tests/model/tlc.cmake, tlc_claude_driver_trace_unit).
    driver.feed(line({kind: 'bus-result', nonce: second.nonce, receipt: 'Off duty: reading.', error: ''}));
    assert.equal((await duty).receipt, 'Off duty: reading.');
    host.harness.emit(result(S));
    await settle();
    const after = host.take().find(m => m.kind === 'ledger');
    assert.ok(after?.kind === 'ledger' && after.action === 'list');
    driver.feed(line({kind: 'bus-result', nonce: after.nonce, receipt: '', error: ''}));
    assert.deepEqual(host.trace.records.map(r => r['op']), [
        'init', 'checked', 'server', 'send', 'bus-send', 'apply', 'push', 'take', 'bus-send', 'bus-send',
        'result', 'bus-send',
    ]);
});

void test('nexus_own and nexus_duty check their fields before asking', async () => {
    const asked: LedgerArgs[] = [];
    const [own, duty] = ledgerTools(args => {
        asked.push(args);
        return Promise.resolve({receipt: 'ok', error: ''});
    });
    const schema = own.inputSchema as unknown as Record<string, {safeParse(v: unknown): {success: boolean}} | undefined>;
    for (const good of ['+90m', '+2h', '2026-12-01T18:00:00Z']) assert.ok(schema['until']?.safeParse(good).success, good);
    for (const bad of ['90m', '+2d', 'tomorrow', '2026-12-01 18:00']) assert.equal(schema['until']?.safeParse(bad).success, false, bad);
    assert.equal(schema['id']?.safeParse('own-0').success, false);
    assert.ok((await own.handler({action: 'declare', id: undefined, what: undefined, until: undefined, how_to_stop: undefined}, {})).isError);
    assert.ok((await own.handler({action: 'release', id: undefined, what: undefined, until: undefined, how_to_stop: undefined}, {})).isError);
    assert.ok((await own.handler({action: 'list', id: 'own-1', what: undefined, until: undefined, how_to_stop: undefined}, {})).isError);
    assert.ok((await duty.handler({state: undefined, until: '+1h', note: undefined}, {})).isError);
    assert.deepEqual(asked, []);
    const listed = await own.handler({action: 'list', id: undefined, what: undefined, until: undefined, how_to_stop: undefined}, {});
    assert.deepEqual(listed.content, [{type: 'text', text: 'ok'}]);
    await duty.handler({state: 'available', until: undefined, note: undefined}, {});
    assert.deepEqual(asked, [{action: 'list', id: undefined, what: undefined, until: undefined, how_to_stop: undefined},
        {action: 'duty', state: 'available', until: undefined, note: undefined}]);
});

void test('nexus_health status meter tracks real Claude fixture shapes, sub-agents, process replacement, and lost resume reset', async () => {
    const bgshell = readFileSync(join(import.meta.dirname, '..', '..', '..', 'test', 'fixtures', 'claude-2.1.322-bgshell.jsonl'), 'utf8')
        .trim().split('\n').map((l) => JSON.parse(l) as SDKMessage);
    const { host, driver } = await started();
    const health = host.harness.start.health;
    assert.ok(health);

    // 1. Before any usage event arrives.
    assert.ok((await health()).endsWith('\nMeter: no usage reported yet.'));

    // 2. Replay init, quota events, root assistant messages (with msg_id deduplication and sub-agent exclusion),
    //    then result with multi-model modelUsage.
    driver.feed(line({ kind: 'send', turn: 1, prompt: 'Inspect usage' }));
    await settle();
    for (const msg of bgshell.slice(0, 6)) {
        host.harness.emit({ ...(msg as unknown as Record<string, unknown>), session_id: S } as unknown as SDKMessage);
    }
    host.harness.emit(rateLimit(S, { rateLimitType: 'five_hour', utilization: 0.22 }));
    host.harness.emit(rateLimit(S, { rateLimitType: 'seven_day', utilization: 0.39 }));
    host.harness.emit(rateLimit(S, { rateLimitType: 'seven_day_fable', utilization: 0.18 }));
    // Root assistant call (deduped by message.id) + sub-agent call (excluded from root context_used/live tokens).
    host.harness.emit({
        type: 'assistant',
        parent_tool_use_id: null,
        session_id: S,
        uuid: '00000000-0000-0000-0000-000000000101',
        message: {
            id: 'msg_live',
            model: 'claude-opus-5-5',
            content: [{ type: 'text', text: 'working' }],
            usage: { input_tokens: 18000, output_tokens: 2000, cache_read_input_tokens: 120000, cache_creation_input_tokens: 4000 },
        },
    } as unknown as SDKMessage);
    host.harness.emit({
        type: 'assistant',
        parent_tool_use_id: 'tool-sub',
        session_id: S,
        uuid: '00000000-0000-0000-0000-000000000102',
        message: {
            id: 'msg_sub',
            model: 'claude-haiku-4-5',
            content: [{ type: 'text', text: 'child' }],
            usage: { input_tokens: 999999, output_tokens: 50000, cache_read_input_tokens: 0, cache_creation_input_tokens: 0 },
        },
    } as unknown as SDKMessage);
    await settle();
    assert.ok((await health()).endsWith('\nMeter: context 144k; tokens 18k in (124k cached), 2k out; quota 5h 78% left, 7d 61% left, 7d Fable 82% left.'));

    // Result updates authoritative multi-model process totals, keeps primary model window (1M vs subagent 200k), and sets cost.
    host.harness.emit({
        ...(result(S, { cost: 0.42 }) as unknown as Record<string, unknown>),
        modelUsage: {
            'claude-opus-5-5': { inputTokens: 18000, outputTokens: 2000, cacheReadInputTokens: 120000, cacheCreationInputTokens: 4000, contextWindow: 1000000 },
            'claude-haiku-4-5': { inputTokens: 1200, outputTokens: 300, cacheReadInputTokens: 0, cacheCreationInputTokens: 0, contextWindow: 200000 },
        },
    } as unknown as SDKMessage);
    await settle();
    assert.ok((await health()).endsWith(
        '\nMeter: context 144k/1M (14%); tokens 19.2k in (124k cached), 2.3k out; cost $0.42; quota 5h 78% left, 7d 61% left, 7d Fable 82% left.',
    ));

    // 3. Process replacement (newProcess on unrecoverable tool drop) folds prior process cost/tokens cleanly.
    const replacedHost = new TestHost();
    replacedHost.untraced = 'The model does not carry tool status or telemetry.';
    let failTools = false;
    let procCount = 0;
    replacedHost.prepare = (h) => {
        const idx = procCount++;
        Object.assign(h, {
            mcpServerStatus: () => Promise.resolve([{
                name: 'nexus',
                status: idx === 0 && failTools ? 'failed' : 'connected',
                error: 'drop',
            }]),
        });
    };
    const replacedDriver = new Driver(replacedHost, { account: 'main', cwd: '/work', settingSources: [] });
    replacedDriver.start();
    await settle();
    replacedDriver.feed(line({ kind: 'send', turn: 1, prompt: 'first proc' }));
    await settle();
    replacedHost.harness.emit(init(S));
    replacedHost.harness.emit({
        ...(result(S, { cost: 0.1 }) as unknown as Record<string, unknown>),
        modelUsage: { 'claude-opus-5-5': { inputTokens: 100, outputTokens: 50, cacheReadInputTokens: 0, cacheCreationInputTokens: 0, contextWindow: 1000000 } },
    } as unknown as SDKMessage);
    await settle();
    failTools = true;
    replacedDriver.feed(line({ kind: 'send', turn: 2, prompt: 'second proc' }));
    await settle();
    assert.equal(replacedHost.harnesses.length, 2);
    replacedHost.harness.emit(init(S));
    replacedHost.harness.emit({
        ...(result(S, { cost: 0.05 }) as unknown as Record<string, unknown>),
        modelUsage: { 'claude-opus-5-5': { inputTokens: 20, outputTokens: 10, cacheReadInputTokens: 0, cacheCreationInputTokens: 0, contextWindow: 1000000 } },
    } as unknown as SDKMessage);
    await settle();
    const replacedHealth = replacedHost.harness.start.health;
    assert.ok(replacedHealth);
    assert.ok((await replacedHealth()).endsWith('\nMeter: context window 1M; tokens 120 in, 60 out; cost $0.15.'));
    replacedDriver.end();

    // 4. Lost --resume id resets conversation meter while keeping quota.
    const lost = new TestHost();
    const lostDriver = new Driver(lost, { account: 'main', cwd: '/work', resume: 'gone-meter', settingSources: [] });
    lostDriver.start();
    await settle();
    lost.take();
    lostDriver.feed(line({ kind: 'send', turn: 1, prompt: 'warm' }));
    await settle();
    lost.harness.emit(init(S));
    lost.harness.emit(rateLimit(S, { rateLimitType: 'five_hour', utilization: 0.25 }));
    // Supply usage with the first (missing-session) result. A successful result would have
    // confirmed the resume, so a later stream error must keep that conversation's meter.
    lost.harness.emit(result('gone-meter', { cost: 0.05, subtype: 'error_during_execution',
        errors: ['No conversation found with session ID: gone-meter'] }));
    await settle();
    assert.equal(lost.harnesses.length, 2);
    const lostHealthAfter = lost.harness.start.health;
    assert.ok(lostHealthAfter);
    assert.ok((await lostHealthAfter()).endsWith('\nMeter: quota 5h 75% left.'));

    lostDriver.end();
    driver.end();
});

// Claude Code's own goal (docs/goals.md, "Per harness"): the server sends `/goal <condition>` or `/goal clear` as a
// prompt, Claude runs it as its command and answers with a local_command_output, and the driver reports that as a goal
// line, so the goal Nexus shows is the one Claude holds. The answers are the words of Claude Code 2.1.322's /goal, read
// from the pinned build (claude-agent-sdk-darwin-arm64 0.3.322); no process, clock or network here.

import assert from 'node:assert/strict';
import { test } from 'node:test';

import type { SDKMessage } from '@anthropic-ai/claude-agent-sdk';

import type { DriverMessage } from '../../src/protocol.js';
import { result } from '../fake-harness.js';
import { line, settle, started } from './host.js';

const S = 'session-1';
const said = (content: string): SDKMessage => ({ type: 'system', subtype: 'local_command_output', content,
    uuid: '00000000-0000-0000-0000-000000000001', session_id: S });
const goals = (out: DriverMessage[]): DriverMessage[] => out.filter((m) => m.kind === 'goal');

void test('goal: Claude\'s "Goal set" is reported as the goal it holds, and its clear as cleared', async () => {
    const { host, driver } = await started();
    host.untraced = 'goal lines are the hub\'s, not models/ClaudeDriver.tla\'s';
    driver.feed(line({ kind: 'send', turn: 1, prompt: '/goal bun test exits 0' }));
    await settle();
    assert.equal(host.harness.prompts.at(-1), '/goal bun test exits 0');     // Claude's own command, as it is
    host.harness.emit(said('Goal set: bun test exits 0'), result(S));
    await settle();
    assert.deepEqual(goals(host.take()), [{ kind: 'goal', state: 'set', text: 'bun test exits 0' }]);
    driver.feed(line({ kind: 'send', turn: 2, prompt: '/goal clear' }));
    await settle();
    host.harness.emit(said('Goal cleared: bun test exits 0'), result(S));
    await settle();
    assert.deepEqual(goals(host.take()), [{ kind: 'goal', state: 'cleared' }]);
});

void test('goal: a goal Claude met (active_goal null) is reported cleared', async () => {
    const { host, driver } = await started();
    host.untraced = 'goal lines are the hub\'s, not models/ClaudeDriver.tla\'s';
    driver.feed(line({ kind: 'send', turn: 1, prompt: '/goal ship it' }));
    await settle();
    host.harness.emit(said('Goal set: ship it'),
        { type: 'active_goal', value: null, uuid: '00000000-0000-0000-0000-000000000002', session_id: S } as unknown as SDKMessage,
        result(S));
    await settle();
    assert.deepEqual(goals(host.take()), [{ kind: 'goal', state: 'set', text: 'ship it' },
        { kind: 'goal', state: 'cleared' }]);
});

void test('goal: Claude\'s refusal, or no answer at all, is reported refused: never a silent goal', async () => {
    const { host, driver } = await started();
    host.untraced = 'goal lines are the hub\'s, not models/ClaudeDriver.tla\'s';
    driver.feed(line({ kind: 'send', turn: 1, prompt: '/goal x' }));
    await settle();
    host.harness.emit(said('/goal can\'t run while hooks are restricted (disableAllHooks or allowManagedHooksOnly is set in settings or by policy).'), result(S));
    await settle();
    const refused = goals(host.take());
    assert.equal(refused.length, 1);
    assert.equal(refused[0]?.kind === 'goal' && refused[0].state, 'refused');
    assert.match(refused[0]?.kind === 'goal' ? refused[0].cause ?? '' : '', /hooks are restricted/);
    // A build without /goal hands the words to the model: the turn ends with no answer from the command.
    driver.feed(line({ kind: 'send', turn: 2, prompt: '/goal y' }));
    await settle();
    host.harness.emit(result(S));
    await settle();
    const none = goals(host.take());
    assert.equal(none.length, 1);
    assert.equal(none[0]?.kind === 'goal' && none[0].state, 'refused');
    // An ordinary prompt with an ordinary command's output says nothing of a goal.
    driver.feed(line({ kind: 'send', turn: 3, prompt: 'hello' }));
    await settle();
    host.harness.emit(said('Some other command said this'), result(S));
    await settle();
    assert.deepEqual(goals(host.take()), []);
});

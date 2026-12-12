// Who in a session made a nexus_secrets call (src/callers.ts): the harness's own stamp on the call, never the request.
// The admin AI's sub-agents are refused exec by the helper (tools/secrets/mcp.go sessionItself) on this word.

import assert from 'node:assert/strict';
import { chmodSync, mkdtempSync, rmSync, writeFileSync } from 'node:fs';
import { tmpdir } from 'node:os';
import { join } from 'node:path';
import { test } from 'node:test';

import type { HookCallbackMatcher, HookInput } from '@anthropic-ai/claude-agent-sdk';

import { Callers, callerHooks, kCallerChild, kCallerMain, withCallerHooks } from '../../src/callers.js';
import { vaultTool } from '../../src/vault.js';

const kSecrets = 'mcp__nexus__nexus_secrets';

/** The PreToolUse input Claude gives the hook for one call: agent_id only when a sub-agent made it. */
function preToolUse(toolName: string, toolUseId: string, agentId?: string): HookInput {
    return {
        hook_event_name: 'PreToolUse', session_id: 's', transcript_path: '/t', cwd: '/w', tool_name: toolName,
        tool_input: {action: 'exec'}, tool_use_id: toolUseId, ...(agentId === undefined ? {} : {agent_id: agentId, agent_type: 'general-purpose'}),
    };
}

async function fire(matchers: HookCallbackMatcher[] | undefined, input: HookInput, toolUseId: string): Promise<unknown[]> {
    const said: unknown[] = [];
    for (const m of matchers ?? []) {
        for (const h of m.hooks) said.push(await h(input, toolUseId, {signal: new AbortController().signal}));
    }
    return said;
}

/** The extra the SDK hands a tool's handler: the request's _meta, where Claude puts the call's tool use id. */
const extraFor = (toolUseId: string): unknown => ({_meta: {'claudecode/toolUseId': toolUseId}});

void test("a sub-agent's call is the child's, the session's own call is main", async () => {
    const callers = new Callers();
    const hooks = callerHooks(callers);
    await fire(hooks.PreToolUse, preToolUse(kSecrets, 'toolu_child', 'agent-7'), 'toolu_child');
    await fire(hooks.PreToolUse, preToolUse(kSecrets, 'toolu_main'), 'toolu_main');
    assert.equal(callers.take(extraFor('toolu_child')), kCallerChild);
    assert.equal(callers.take(extraFor('toolu_main')), kCallerMain);
});

void test('a call the hook never saw is a child, and a word is taken once', async () => {
    const callers = new Callers();
    const hooks = callerHooks(callers);
    assert.equal(callers.take(undefined), kCallerChild, 'no extra at all');
    assert.equal(callers.take({}), kCallerChild, 'no _meta');
    assert.equal(callers.take(extraFor('toolu_never')), kCallerChild, 'an id the hook did not see');
    await fire(hooks.PreToolUse, preToolUse(kSecrets, 'toolu_once'), 'toolu_once');
    assert.equal(callers.take(extraFor('toolu_once')), kCallerMain);
    assert.equal(callers.take(extraFor('toolu_once')), kCallerChild, 'the same id again is not vouched for');
});

void test('the hook records only nexus_secrets calls, decides nothing itself, and keeps a bounded record', async () => {
    const callers = new Callers();
    const hooks = callerHooks(callers);
    assert.deepEqual(await fire(hooks.PreToolUse, preToolUse('Bash', 'toolu_bash'), 'toolu_bash'), [{}]);
    assert.equal(callers.take(extraFor('toolu_bash')), kCallerChild);
    await fire(hooks.PreToolUse, preToolUse('nexus_secrets', 'toolu_alias'), 'toolu_alias');
    assert.equal(callers.take(extraFor('toolu_alias')), kCallerMain, 'the alias names the same tool');
    for (let i = 0; i <= Callers.kMost; i++) await fire(hooks.PreToolUse, preToolUse(kSecrets, `toolu_${i}`), `toolu_${i}`);
    assert.equal(callers.take(extraFor('toolu_0')), kCallerChild, 'the oldest goes past the bound');
    assert.equal(callers.take(extraFor(`toolu_${Callers.kMost}`)), kCallerMain);
});

void test("the wall's and the root rule's hooks still run beside the caller hook", async () => {
    const callers = new Callers();
    const deny = {hookSpecificOutput: {hookEventName: 'PreToolUse' as const, permissionDecision: 'deny' as const, permissionDecisionReason: 'no'}};
    const merged = withCallerHooks({PreToolUse: [{hooks: [async () => Promise.resolve(deny)]}]}, callers);
    const said = await fire(merged.PreToolUse, preToolUse(kSecrets, 'toolu_both'), 'toolu_both');
    assert.deepEqual(said, [{}, deny]);
    assert.equal(callers.take(extraFor('toolu_both')), kCallerMain);
    assert.equal(withCallerHooks(undefined, callers).PreToolUse?.length, 1);
});

// The vault tool hands the helper the caller word as its last argument, from the harness's stamp; the request's own
// fields reach the helper's standard input only, where the helper refuses an unknown one (tools/secrets/mcp.go).
void test("the vault tool's helper hears the caller from the hook, never from the request", async () => {
    const dir = mkdtempSync(join(tmpdir(), 'callers-'));
    try {
        const helper = join(dir, 'nexus-secrets');
        writeFileSync(helper, '#!/bin/sh\nprintf "%s\\n" "$@"\n');
        chmodSync(helper, 0o700);
        const callers = new Callers();
        const hooks = callerHooks(callers);
        const t = vaultTool(() => ({helper, store: '/srv/vault/rowan/work', project: '/w'}), callers);
        const claim = {action: 'exec', only: ['K'], command: ['x'], caller: 'main', child: false};

        await fire(hooks.PreToolUse, preToolUse(kSecrets, 'toolu_c', 'agent-1'), 'toolu_c');
        const child = await t.handler(claim, extraFor('toolu_c'));
        assert.deepEqual(child.content, [{type: 'text', text: `mcp-call\n/srv/vault/rowan/work\n/w\n${kCallerChild}\n`}]);

        await fire(hooks.PreToolUse, preToolUse(kSecrets, 'toolu_m'), 'toolu_m');
        const main = await t.handler(claim, extraFor('toolu_m'));
        assert.deepEqual(main.content, [{type: 'text', text: `mcp-call\n/srv/vault/rowan/work\n/w\n${kCallerMain}\n`}]);

        const unseen = await t.handler(claim, {_meta: {'claudecode/toolUseId': 'toolu_m', caller: 'main'}});
        assert.deepEqual(unseen.content, [{type: 'text', text: `mcp-call\n/srv/vault/rowan/work\n/w\n${kCallerChild}\n`}]);
    } finally {
        rmSync(dir, {recursive: true, force: true});
    }
});

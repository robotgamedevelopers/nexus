// Later work a stop could not clear (src/later-work.ts; Glenn, 2026-12-10: "If the AI has any tasks or timers set in
// their own harness for the session being stopped, they are cleared on /stop"): a durable cron and a remote trigger
// outlive the harness process the stop ends, so both are refused before they are made, by the admin's hook (no
// sandbox) and the wall's alike; a session cron, its list and its delete, and a /loop wakeup go, since the stop ends
// them with the process.

import assert from 'node:assert/strict';
import { test } from 'node:test';

import { laterWorkRefusal } from '../../src/later-work.js';
import { rootHooks } from '../../src/wall.js';

void test('a durable cron and a remote trigger are refused, saying what to use instead', () => {
    const durable = laterWorkRefusal('CronCreate', { cron: '*/5 * * * *', prompt: 'check', durable: true });
    assert.match(durable ?? '', /durable crons/);
    assert.match(durable ?? '', /nexus_bus_send/);
    assert.match(laterWorkRefusal('RemoteTrigger', { action: 'run' }) ?? '', /remote triggers/);
});

void test('what the stop ends with the process goes', () => {
    assert.equal(laterWorkRefusal('CronCreate', { cron: '*/5 * * * *', prompt: 'check' }), undefined);
    assert.equal(laterWorkRefusal('CronCreate', { cron: '*/5 * * * *', prompt: 'check', durable: false }), undefined);
    assert.equal(laterWorkRefusal('CronDelete', { id: 'c1' }), undefined);
    assert.equal(laterWorkRefusal('CronList', {}), undefined);
    assert.equal(laterWorkRefusal('ScheduleWakeup', { delaySeconds: 60, reason: 'r', prompt: '/loop x' }), undefined);
    assert.equal(laterWorkRefusal('Bash', { command: 'sleep 1', run_in_background: true }), undefined);
});

void test('the admin\'s hook refuses a durable cron, end to end', async () => {
    const hook = rootHooks('/home/person/NexusWorkspaces/ai', '/home/person', (p) => p).PreToolUse?.[0]?.hooks[0];
    assert.ok(hook !== undefined);
    const ask = async (tool: string, input: Record<string, unknown>): Promise<unknown> => hook({
        hook_event_name: 'PreToolUse', tool_name: tool, tool_input: input, cwd: '/home/person/NexusWorkspaces/ai',
        session_id: 's', transcript_path: '', tool_use_id: 't',
    } as never, 't', { signal: new AbortController().signal });
    const refused = await ask('CronCreate', { cron: '0 9 * * *', prompt: 'p', durable: true }) as
        { hookSpecificOutput?: Partial<Record<string, string>> };
    assert.equal(refused.hookSpecificOutput?.['permissionDecision'], 'deny');
    assert.deepEqual(await ask('CronCreate', { cron: '0 9 * * *', prompt: 'p' }), {});
});

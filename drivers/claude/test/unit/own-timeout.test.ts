// The AI sets its own timeout on a tool that waits or runs, of any length (roadmap t-fh-own-timeout; Glenn, 2026-12-05:
// "A tool timeout should be whatever length of time you want to set. There doesn't need to be a limit."). tools.json's
// timeoutArg is the one definition of each tool's default and the driver's margin past it; the schema Claude is shown
// carries the argument with no maximum, and nothing in the driver cuts a call before its own seconds. The rpc driver's
// side is drivers/rpc/test_own_timeout.py. No clock: every timer here is a fake that fires when the test says.

import assert from 'node:assert/strict';
import { chmodSync, mkdtempSync, rmSync, writeFileSync } from 'node:fs';
import { join } from 'node:path';
import { test } from 'node:test';

import { brokerTimeoutMs } from '../../src/broker.js';
import { kMcpServerTimeoutMs, kSecretToolTimeoutMs } from '../../src/driver.js';
import { kTimerMaxMs, later, servedLever, servedSeconds, servedTimeout, servedWait, timeoutWords } from '../../src/served.js';
import { callHelperWith, helperWait } from '../../src/tool-helper.js';
import { listedTools } from '../../src/tool-check.js';

// Every tool whose call waits or runs for a time the AI can set that Claude is given (project_shell is the rpc
// harnesses' own shell; Claude runs commands in its own, whose timeout it sets itself).
const kLevers = ['nexus_ssh', 'nexus_github', 'nexus_fleet', 'nexus_sandbox', 'nexus_go_cache_clean', 'nexus_secrets', 'nexus_registry'];
// Far past any ceiling a tool ever had (14400, 3600, 600).
const kYear = 365 * 24 * 3600;

void test('no lever has a ceiling; each has a default and a margin, and the driver waits for the call\'s own seconds', () => {
    for (const key of [...kLevers, 'project_shell']) {
        const lever = servedLever(key);
        assert.ok(lever.default >= 1 && lever.margin > 0, key);
        assert.equal('max' in lever, false, `${key} has a ceiling`);
        const action = key === 'nexus_secrets' ? 'exec' : key === 'nexus_registry' ? 'registry' : undefined;
        assert.ok(servedWait(key, {action}) >= lever.default, key);
        assert.equal(servedWait(key, {action, timeoutSeconds: kYear}), kYear + lever.margin, key);
    }
    assert.equal(helperWait('nexus_secrets', 'exec', {timeoutSeconds: kYear}), kYear + servedLever('nexus_secrets').margin);
    assert.equal(helperWait('nexus_secrets', 'names', {}), servedTimeout('nexus_secrets', 'names'));
    assert.equal(brokerTimeoutMs('nexus_ssh', {action: 'run', timeoutSeconds: kYear}), (kYear + servedLever('nexus_ssh').margin + 60) * 1000);
    // A login has no default deadline: it runs until the gate answers, or for the AI's own timeoutSeconds.
    assert.equal(brokerTimeoutMs('nexus_ssh', {action: 'login', host: 'web', login: 'web-deploy', command: 'sites'}), Number.POSITIVE_INFINITY);
    assert.equal(brokerTimeoutMs('nexus_ssh', {action: 'login', timeoutSeconds: kYear}), (kYear + servedLever('nexus_ssh').margin + 60) * 1000);
    assert.notEqual(brokerTimeoutMs('nexus_ssh', {action: 'run'}), Number.POSITIVE_INFINITY);
});

void test('any whole number of seconds from 1 up is taken; anything else is refused in words', () => {
    assert.equal(servedSeconds(undefined, 600), 600);
    for (const good of [1, 14401, kYear, Number.MAX_SAFE_INTEGER]) assert.equal(servedSeconds(good, 600), good);
    for (const bad of [0, -1, 1.5, '60', true, Number.NaN, Number.POSITIVE_INFINITY]) assert.equal(servedSeconds(bad, 600), undefined, String(bad));
    assert.match(timeoutWords(), /1 or more \(any length you want; there is no upper limit\)/u);
});

void test('Claude is shown the argument on every lever with no maximum', async () => {
    const tools = await listedTools();
    for (const key of kLevers) {
        const listed = tools.filter((t) => t.name === key);
        assert.ok(listed.length > 0, `${key} is in no listing`);
        for (const tool of listed) {
            const props = (tool.inputSchema as { properties: Record<string, { type?: string; maximum?: number; description?: string } | undefined> }).properties;
            const arg = props['timeoutSeconds'];
            assert.ok(arg, `${tool.listing}: ${key} has no timeoutSeconds`);
            assert.equal(arg.type, 'integer', key);
            // tools.json gives no maximum; zod's whole number is a safe integer, so the listing made from it may carry
            // Number.MAX_SAFE_INTEGER (about 285 million years in seconds), which is no ceiling.
            assert.ok(arg.maximum === undefined || arg.maximum >= Number.MAX_SAFE_INTEGER, `${tool.listing}: ${key} has a ceiling of ${String(arg.maximum)}`);
            assert.match(arg.description ?? '', /no upper limit/u, key);
            if (['nexus_fleet', 'nexus_sandbox', 'nexus_go_cache_clean'].includes(key))
                assert.ok(arg.description?.includes(`default ${servedLever(key).default}`), key);
        }
    }
});

void test('the MCP server waits as long as the SDK can, past every tool\'s own deadline', () => {
    assert.equal(kMcpServerTimeoutMs, kTimerMaxMs);
    assert.ok(kMcpServerTimeoutMs > kSecretToolTimeoutMs);
    assert.ok(kMcpServerTimeoutMs > servedTimeout('nexus_fleet') * 1000);
});

void test('a timer of any length is set again past what one JavaScript timer holds, and fires only at its end', () => {
    const armed: number[] = [];
    let fire: () => void = () => undefined;
    let fired = 0;
    const set = (f: () => void, ms: number): unknown => { armed.push(ms); fire = f; return undefined; };
    later(() => { fired += 1; }, 2 * kTimerMaxMs + 5, set);
    assert.deepEqual(armed, [kTimerMaxMs]);
    fire();
    assert.deepEqual(armed, [kTimerMaxMs, kTimerMaxMs]);
    fire();
    assert.deepEqual(armed, [kTimerMaxMs, kTimerMaxMs, 5]);
    assert.equal(fired, 0);
    fire();
    assert.equal(fired, 1);
    const cancel = later(() => { fired += 1; }, 10, set);
    cancel();
    fire();
    assert.equal(fired, 1, 'a cancelled timer never fires');
    // Infinity (a login with no timeoutSeconds) is set again for ever and never fires.
    armed.length = 0;
    later(() => { fired += 1; }, Number.POSITIVE_INFINITY, set);
    for (let i = 0; i < 3; i++) fire();
    assert.deepEqual(armed, [kTimerMaxMs, kTimerMaxMs, kTimerMaxMs, kTimerMaxMs]);
    assert.equal(fired, 1, 'an endless timer never fires');
});

void test('a helper call that runs out says it timed out, with its limit, never that it failed', async () => {
    // The fake timer fires as soon as the helper starts, and the helper (a sleep) is killed then: no real time.
    const dir = mkdtempSync(join(process.cwd(), '.own-timeout-test-'));
    try {
        const helper = join(dir, 'nexus-slow');
        writeFileSync(helper, '#!/bin/sh\nexec sleep 600\n');
        chmodSync(helper, 0o700);
        const call = callHelperWith((f) => { setImmediate(f); return undefined; });
        const result = await call('nexus_secrets', helper, {action: 'exec', timeoutSeconds: 30});
        const text = result.content[0]?.text ?? '';
        assert.equal(result.isError, true);
        // The wait is the longer of tools.json's for exec and the call's own seconds with the margin.
        assert.equal(text, `Timed out after ${helperWait('nexus_secrets', 'exec', {timeoutSeconds: 30})} s (the limit), killed: nexus-slow did not answer in time.`);
        assert.doesNotMatch(text, /fail/iu);
    } finally {
        rmSync(dir, { recursive: true, force: true });
    }
});

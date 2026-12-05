// The AI sets its own timeout on a tool that waits or runs, up to a high ceiling (roadmap t-fh-own-timeout). tools.json's
// timeoutArg is the one definition of each tool's default and ceiling; the schema Claude is shown carries the argument, and
// the servers' waits are as long as the ceiling needs. The rpc driver's side is drivers/rpc/test_own_timeout.py. No clock.

import assert from 'node:assert/strict';
import { test } from 'node:test';

import { kBrokerTimeoutMs } from '../../src/broker.js';
import { mcpServerTimeoutMs } from '../../src/driver.js';
import { kNovaTimeoutMs } from '../../src/nova.js';
import { servedLever, servedTimeout } from '../../src/served.js';
import { listedTools } from '../../src/tool-check.js';

// Every tool whose call waits or runs for a time the AI can set that Claude is given (project_shell is the rpc
// harnesses' own shell; Claude runs commands in its own, whose timeout it sets itself).
const kLevers = ['nexus_ssh', 'nexus_github', 'nexus_fleet', 'nexus_sandbox', 'nexus_go_cache_clean'];
const kCeiling = 14400;

void test('every lever has the one ceiling and a margin for the driver\'s wait', () => {
    for (const key of [...kLevers, 'project_shell']) {
        const { default: fallback, max } = servedLever(key);
        assert.equal(max, kCeiling, key);
        assert.ok(fallback >= 1 && fallback <= max, key);
        assert.equal(servedTimeout(key), max + 60, key);
    }
});

void test('Claude is shown the argument on every lever with the tools.json ceiling', async () => {
    const tools = await listedTools();
    for (const key of kLevers) {
        const listed = tools.filter((t) => t.name === key);
        assert.ok(listed.length > 0, `${key} is in no listing`);
        for (const tool of listed) {
            const props = (tool.inputSchema as { properties: Record<string, { type?: string; maximum?: number } | undefined> }).properties;
            const arg = props['timeoutSeconds'];
            assert.ok(arg, `${tool.listing}: ${key} has no timeoutSeconds`);
            assert.equal(arg.type, 'integer', key);
            assert.equal(arg.maximum, servedLever(key).max, `${tool.listing}: ${key}`);
        }
    }
});

void test('the servers wait as long as the ceiling needs, so the tool\'s own timeout answers first', () => {
    assert.ok(kNovaTimeoutMs >= (kCeiling + 60) * 1000);
    assert.ok(kBrokerTimeoutMs >= (kCeiling + 60) * 1000);
    assert.ok(mcpServerTimeoutMs(true, false) > kNovaTimeoutMs);
    assert.ok(mcpServerTimeoutMs(false, true) > kBrokerTimeoutMs);
    assert.ok(mcpServerTimeoutMs(false, false) < kCeiling * 1000, 'with neither, only the secret dialog\'s deadline');
});

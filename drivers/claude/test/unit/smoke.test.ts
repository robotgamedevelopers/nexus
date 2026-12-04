// The harness smoke for Claude: the driver started (over its fake harness, test/fake-harness.ts) hands the harness its
// start, and the MCP server made from that start (nexusMcpServer, what main.ts gives Claude) must answer initialize
// and tools/list with every tool, each with arguments that are an object and a pattern every harness compiles. A
// harness builds its toolbox from that list before any turn, and one tool it refuses stops the AI (2026-12-01).
// In-process: an in-memory transport, no harness process, nothing reached. drivers/rpc/test_harness_smoke.py is the
// same smoke for Codex, Grok, Muse and Antigravity.

import assert from 'node:assert/strict';
import { test } from 'node:test';

import { Client } from '@modelcontextprotocol/sdk/client/index.js';
import { InMemoryTransport } from '@modelcontextprotocol/sdk/inMemory.js';

import { nexusMcpServer } from '../../src/driver.js';
import { patterns, refusedByRe2 } from '../../src/tool-check.js';
import { line, started } from './host.js';

void test('the smoke refuses the pattern that stopped Emma', () => {
    assert.ok(refusedByRe2('^(?!(?:run|worker|dash)(?: |$))[a-z][a-z-]{0,31}( [a-z][a-z-]{0,31}){0,2}$'));
    assert.ok(!refusedByRe2('^[a-z][a-z-]{0,31}( [a-z][a-z-]{0,31}){0,2}$'));
});

void test('Claude builds its toolbox from the server the driver hands it, with every tool', async () => {
    const { host, driver } = await started({ busSender: 'ada@127.0.0.1:6379' });
    driver.feed(line({ kind: 'server', features: ['native-bus', 'bus-status'] }));
    const mcp = nexusMcpServer(host.harness.start);
    const [clientSide, serverSide] = InMemoryTransport.createLinkedPair();
    const client = new Client({ name: 'claude-smoke', version: '1' });
    await mcp.instance.connect(serverSide);
    await client.connect(clientSide);
    try {
        const { tools } = await client.listTools();
        const names = tools.map((t) => t.name);
        for (const name of ['nexus_ask_secret', 'nexus_sprint', 'nexus_bus_send', 'nexus_bus_status', 'nexus_roadmap',
            'nexus_tools', 'nexus_cairn', 'nexus_reserve', 'nexus_secrets', 'nexus_config', 'nexus_fleet', 'nexus_health']) {
            assert.ok(names.includes(name), `${name} not listed: ${names.join(' ')}`);
        }
        for (const t of tools) {
            assert.equal(t.inputSchema.type, 'object', t.name);
            for (const p of patterns(t.inputSchema)) assert.ok(!refusedByRe2(p), `${t.name}: ${p}`);
        }
    } finally {
        await client.close();
        await mcp.instance.close();
        driver.end();
    }
});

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
import { line, started } from './host.js';

// What Go's regexp (RE2) lacks: lookaround, atomic groups, backreferences, possessive quantifiers. The whole check is
// tools/schemacheck's (the tool-schemas job); this is the smoke's.
const kNotRe2 = [/\(\?[=!]/u, /\(\?<[=!]/u, /\(\?>/u, /(?<!\\)(?:\\\\)*\\[1-9]/u, /(?<!\\)[*+?}]\+/u];

function patterns(schema: unknown): string[] {
    if (!schema || typeof schema !== 'object') return [];
    const s = schema as Record<string, unknown>;
    const own = typeof s['pattern'] === 'string' ? [s['pattern']] : [];
    const nested = ['properties', 'patternProperties'].flatMap((k) =>
        Object.values((s[k] ?? {}) as Record<string, unknown>).flatMap(patterns));
    const keys = Object.keys(s['patternProperties'] ?? {});
    return [...own, ...keys, ...nested, ...patterns(s['items']), ...patterns(s['additionalProperties'])];
}

export function refusedByRe2(pattern: string): boolean {
    return kNotRe2.some((construct) => construct.test(pattern));
}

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
            'nexus_tools', 'nexus_cairn', 'nexus_reserve', 'nexus_secrets', 'nexus_config', 'nexus_fleet']) {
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

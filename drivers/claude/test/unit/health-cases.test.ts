// The shared nexus_health cases (tests/driver/health_cases.json), answered by the Claude driver for Claude through its
// own nexus_health, listed by its MCP server and called as Claude calls it: the bus asked once for pending when the
// server answers bus queries (the answer fed back as the server's bus-result), else named by the kind of bus the AI
// has, and the sub-agents Claude started, by their descriptions. drivers/rpc/test_health_cases.py answers the same
// cases for Codex, Grok, Antigravity and Muse. The harness is a fake: no real time, no server, no network.

import assert from 'node:assert/strict';
import {readFileSync} from 'node:fs';
import {test} from 'node:test';

import { Client } from '@modelcontextprotocol/sdk/client/index.js';
import { InMemoryTransport } from '@modelcontextprotocol/sdk/inMemory.js';

import type {SDKMessage} from '@anthropic-ai/claude-agent-sdk';
import {nexusMcpServer} from '../../src/driver.js';
import {healthText, type HealthBus, type MeterSnapshot} from '../../src/health.js';
import {init, rateLimit, result} from '../fake-harness.js';
import {line, settle, started} from './host.js';

interface Case {name: string; harness: string; drops: [string, string][]; bus: HealthBus; capacity: string; meter?: MeterSnapshot; answer: string; agents?: string[]}

// From dist/test/unit to the repository's root.
const kCorpus = JSON.parse(readFileSync(new URL('../../../../../tests/driver/health_cases.json', import.meta.url), 'utf8')) as {cases: Case[]};
const S = 'session-1';

void test('the answer is the same words for every harness', () => {
    for (const c of kCorpus.cases) assert.equal(healthText(c.drops, c.bus, c.capacity, c.meter), c.answer, c.name);
});

void test('the driver answers every Claude case through its own nexus_health', async () => {
    const mine = kCorpus.cases.filter((c) => c.harness === 'claude');
    assert.ok(mine.length > 0, 'no claude case in tests/driver/health_cases.json');
    for (const c of mine) {
        assert.deepEqual(c.drops, [], `${c.name}: a Claude case starts with tools that never dropped (tool-link-cases.test.ts drops them)`);
        const { host, driver } = await started(c.bus.kind === 'sender' ? { busSender: 'ada@127.0.0.1:6379' } : {});
        const features = c.bus.kind === 'query' ? ['native-bus', 'bus-status'] : c.bus.kind === 'native' ? ['native-bus'] : [];
        driver.feed(line({ kind: 'server', features }));
        let nextTurn = 1;
        if (c.meter !== undefined) {
            driver.feed(line({ kind: 'send', turn: nextTurn++, prompt: 'Warm up session telemetry' }));
            await settle();
            host.harness.emit(init(S));
            for (const q of c.meter.quota ?? []) {
                const rateLimitType = q.model === 'Fable' ? 'seven_day_fable' : q.minutes === 300 ? 'five_hour' : 'seven_day';
                host.harness.emit(rateLimit(S, { rateLimitType, utilization: q.used_percent / 100 }));
            }
            if (c.meter.context_used !== undefined) {
                host.harness.emit({
                    type: 'assistant',
                    parent_tool_use_id: null,
                    session_id: S,
                    uuid: '00000000-0000-0000-0000-000000000010',
                    message: {
                        id: 'msg-warm',
                        model: 'claude-opus-5-5',
                        content: [{ type: 'text', text: 'ready' }],
                        usage: {
                            input_tokens: c.meter.context_used,
                            output_tokens: 0,
                            cache_read_input_tokens: 0,
                            cache_creation_input_tokens: 0,
                        },
                    },
                } as unknown as SDKMessage);
            }
            const t = c.meter.tokens;
            const win = c.meter.context_window;
            host.harness.emit({
                ...(result(S, c.meter.cost_usd === undefined ? {} : { cost: c.meter.cost_usd }) as Record<string, unknown>),
                ...(t !== undefined || win !== undefined ? {
                    modelUsage: {
                        'claude-opus-5-5': {
                            inputTokens: t?.input ?? 0,
                            outputTokens: t?.output ?? 0,
                            cacheReadInputTokens: t?.cached_read ?? 0,
                            cacheCreationInputTokens: t?.cached_write ?? 0,
                            ...(win === undefined ? {} : { contextWindow: win }),
                        },
                    },
                } : {}),
            } as unknown as SDKMessage);
            await settle();
        }
        driver.feed(line({ kind: 'send', turn: nextTurn, prompt: 'Check the house before the long build' }));
        await settle();
        const base = { type: 'system', uuid: '00000000-0000-0000-0000-000000000000', session_id: S } as const;
        for (const [i, description] of (c.agents ?? []).entries())
            host.harness.emit({ ...base, subtype: 'task_started', task_type: 'local_agent', task_id: `agent-${i}`, description } as const);
        await settle();
        host.take();
        const mcp = nexusMcpServer(host.harness.start);
        const [clientSide, serverSide] = InMemoryTransport.createLinkedPair();
        const client = new Client({ name: 'health-cases', version: '1' });
        await mcp.instance.connect(serverSide);
        await client.connect(clientSide);
        try {
            assert.ok((await client.listTools()).tools.some((t) => t.name === 'nexus_health'), c.name);
            const call = client.callTool({ name: 'nexus_health', arguments: {} });
            await settle();
            const asked = host.take().filter((m) => m.kind === 'bus-query');
            if (c.bus.kind === 'query') {
                const query = asked[0];
                assert.ok(asked.length === 1 && query?.kind === 'bus-query', c.name);
                assert.equal(query.action, 'pending', c.name);
                driver.feed(line({ kind: 'bus-result', nonce: query.nonce, receipt: c.bus.error ? '' : c.bus.text, error: c.bus.error ? c.bus.text : '' }));
            } else assert.deepEqual(asked, [], `${c.name}: nothing asked of a server that answers no bus query`);
            const answer = await call;
            assert.deepEqual(answer.content, [{ type: 'text', text: c.answer }], c.name);
            assert.ok(!answer.isError, c.name);
        } finally {
            await client.close();
            await mcp.instance.close();
            driver.end();
        }
    }
});

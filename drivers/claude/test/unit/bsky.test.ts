// Tests for nexus_bsky in the Claude driver (drivers/claude/src/bsky.ts, roadmap t-v1-bsky-min).

import assert from 'node:assert/strict';
import { test } from 'node:test';

import { Client } from '@modelcontextprotocol/sdk/client/index.js';
import { InMemoryTransport } from '@modelcontextprotocol/sdk/inMemory.js';
import { ToolListChangedNotificationSchema } from '@modelcontextprotocol/sdk/types.js';

import { bskyFields, kBskyCrossAiRefusal, type BskyBinding } from '../../src/bsky.js';
import { secretMcpServer, type HarnessStart } from '../../src/driver.js';
import { type DriverMessage } from '../../src/protocol.js';
import { line, settle, started, type TestHost } from './host.js';

function bsky(start: HarnessStart): BskyBinding {
    assert.ok(start.bsky);
    return start.bsky;
}

async function connected(start: HarnessStart) {
    const mcp = secretMcpServer(start.askSecret, undefined, undefined, undefined, undefined, undefined, undefined,
        undefined, undefined, undefined, undefined, undefined, undefined, undefined, undefined, undefined,
        undefined, undefined, bsky(start));
    const client = new Client({ name: 'bsky-test', version: '1' });
    let changed = 0;
    client.setNotificationHandler(ToolListChangedNotificationSchema, () => { changed++; });
    const [x, y] = InMemoryTransport.createLinkedPair();
    await mcp.instance.connect(y);
    await client.connect(x);
    const hasBsky = async () => (await client.listTools()).tools.some((t) => t.name === 'nexus_bsky');
    return { client, hasBsky, changed: () => changed, close: async () => { await client.close(); await mcp.instance.close(); } };
}

function bskyLine(host: TestHost): Extract<DriverMessage, { kind: 'bsky' }> | undefined {
    const found = host.take().find((m) => m.kind === 'bsky');
    return found?.kind === 'bsky' ? found : undefined;
}

void test('nexus_bsky is offered only when the server line names "bsky"', async () => {
    const { host, driver } = await started();
    const mcp = await connected(host.harness.start);
    try {
        assert.equal(await mcp.hasBsky(), false);
        driver.feed(line({ kind: 'server', features: ['bsky'] }));
        await settle();
        assert.equal(await mcp.hasBsky(), true);
        assert.ok(mcp.changed() > 0);
    } finally {
        await mcp.close();
    }
});

void test('nexus_bsky sends a bsky line for each verb and relays bus-result', async () => {
    const { host, driver } = await started();
    driver.feed(line({ kind: 'server', features: ['bsky'] }));
    const mcp = await connected(host.harness.start);
    try {
        driver.feed(line({ kind: 'send', turn: 2, prompt: 'go' }));
        await settle();
        host.take();
        const cases = [
            [{ action: 'timeline', limit: 10 }, { action: 'timeline', limit: 10 }],
            [{ action: 'notifications' }, { action: 'notifications' }],
            [{ action: 'post', text: 'hello world' }, { action: 'post', text: 'hello world' }],
            [{ action: 'reply', text: 'hi', uri: 'at://did:plc:abc/app.bsky.feed.post/1' },
                { action: 'reply', text: 'hi', uri: 'at://did:plc:abc/app.bsky.feed.post/1' }],
            [{ action: 'follow', actor: 'alice.bsky.social' }, { action: 'follow', actor: 'alice.bsky.social' }],
        ] as const;
        for (const [args, fields] of cases) {
            const pending = mcp.client.callTool({ name: 'nexus_bsky', arguments: args });
            await settle();
            const sent = bskyLine(host);
            assert.ok(sent);
            assert.deepEqual(sent, { kind: 'bsky', turn: 2, nonce: sent.nonce, ...fields });
            driver.feed(line({ kind: 'bus-result', nonce: sent.nonce, receipt: 'ok', error: '' }));
            const r = await pending;
            assert.notEqual(r.isError, true);
            assert.deepEqual(r.content, [{ type: 'text', text: 'ok' }]);
        }
    } finally {
        await mcp.close();
    }
});

void test('nexus_bsky refuses naming another AI or credential and invalid inputs before sending', () => {
    const refused = (args: Record<string, unknown>): string => {
        const r = bskyFields(args);
        if (typeof r !== 'string') assert.fail('expected refusal string');
        return r;
    };
    for (const key of ['ai', 'account', 'credential', 'secret', 'handle', 'password', 'as', 'from']) {
        assert.equal(refused({ action: 'timeline', [key]: 'stella' }), kBskyCrossAiRefusal);
    }
    assert.equal(refused({ action: 'follow', actor: 'BSKY_STELLA_APP_PASSWORD' }), kBskyCrossAiRefusal);
    assert.match(refused({ action: 'post', text: 'a'.repeat(301) }), /300 graphemes/u);
    assert.match(refused({ action: 'post', text: 'é'.repeat(1501) }), /3000 bytes/u);
    assert.match(refused({ action: 'reply', text: 'x', uri: 'https://bsky.app' }), /at:\/\//u);
    assert.match(refused({ action: 'timeline', limit: 51 }), /1 to 50/u);
    assert.match(refused({ action: 'timeline', extra: 'x' }), /Unknown field/u);
});

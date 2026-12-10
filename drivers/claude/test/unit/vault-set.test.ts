import assert from 'node:assert/strict';
import { test } from 'node:test';

import { Client } from '@modelcontextprotocol/sdk/client/index.js';
import { InMemoryTransport } from '@modelcontextprotocol/sdk/inMemory.js';

import { secretMcpServer } from '../../src/driver.js';
import { line, settle, started } from './host.js';

void test('nexus_secrets action=set writes vault ask-secret and returns stored, cancelled, or refused', async () => {
    const { host, driver } = await started();
    driver.feed(line({ kind: 'server', features: ['secrets'] }));
    await settle();
    const start = host.harness.start;
    const mcp = secretMcpServer(
        start.askSecret, undefined, undefined, undefined, undefined, undefined, undefined, undefined,
        () => ({ helper: '/bin/false', store: '/tmp/vault/emma/a1' }),
        undefined, undefined, undefined, undefined, undefined, undefined, undefined, undefined, undefined,
        undefined, undefined, start.askVaultSecret,
    );
    const [x, y] = InMemoryTransport.createLinkedPair();
    const client = new Client({ name: 'vault-set-test', version: '1' });
    await mcp.instance.connect(y);
    await client.connect(x);
    try {
        driver.feed(line({ kind: 'send', turn: 1, prompt: 'need key' }));
        await settle();
        host.take();

        const invalid = await client.callTool({ name: 'nexus_secrets', arguments: { action: 'set', name: '1BAD' } });
        assert.match((invalid.content as [{ text: string }])[0].text, /^refused: malformed/u);

        const p1 = client.callTool({ name: 'nexus_secrets', arguments: { action: 'set', name: 'MINIMAX_API_KEY' } });
        await settle();
        const sent1 = host.take().find((m) => m.kind === 'ask-secret');
        assert.deepEqual(sent1, { kind: 'ask-secret', ask: 1, account: '', what: 'MINIMAX_API_KEY', why: '', vault: true });
        driver.feed(line({ kind: 'secret', ask: 1, outcome: 'stored' }));
        assert.deepEqual((await p1).content, [{ type: 'text', text: 'stored' }]);

        const p2 = client.callTool({ name: 'nexus_secrets', arguments: { action: 'set', name: 'SECOND_KEY' } });
        await settle();
        driver.feed(line({ kind: 'secret', ask: 2, outcome: 'refused', reason: 'cancelled' }));
        assert.deepEqual((await p2).content, [{ type: 'text', text: 'cancelled' }]);

        const p3 = client.callTool({ name: 'nexus_secrets', arguments: { action: 'set', name: 'THIRD_KEY' } });
        await settle();
        driver.feed(line({ kind: 'secret', ask: 3, outcome: 'refused', reason: 'no account' }));
        assert.deepEqual((await p3).content, [{ type: 'text', text: 'refused: no account' }]);
    } finally {
        await client.close();
        await mcp.instance.close();
    }
});

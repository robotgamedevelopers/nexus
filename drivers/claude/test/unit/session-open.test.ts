import assert from 'node:assert/strict';
import { test } from 'node:test';

import { Client } from '@modelcontextprotocol/sdk/client/index.js';
import { InMemoryTransport } from '@modelcontextprotocol/sdk/inMemory.js';
import { ToolListChangedNotificationSchema } from '@modelcontextprotocol/sdk/types.js';

import { secretMcpServer, type HarnessStart } from '../../src/driver.js';
import type { DriverMessage } from '../../src/protocol.js';
import { sessionOpenFields, type SessionOpenBinding } from '../../src/session-open.js';
import { line, settle, started, type TestHost } from './host.js';

function sessionOpen(start: HarnessStart): SessionOpenBinding {
    assert.ok(start.sessionOpen);
    return start.sessionOpen;
}

async function connected(start: HarnessStart) {
    const mcp = secretMcpServer(start.askSecret, undefined, undefined, undefined, undefined, undefined, undefined,
        undefined, undefined, undefined, undefined, undefined, undefined, undefined, undefined, undefined, undefined,
        undefined, undefined, undefined, undefined, sessionOpen(start));
    const client = new Client({ name: 'session-open-test', version: '1' });
    let changed = 0;
    client.setNotificationHandler(ToolListChangedNotificationSchema, () => { changed++; });
    const [x, y] = InMemoryTransport.createLinkedPair();
    await mcp.instance.connect(y);
    await client.connect(x);
    const offered = async (): Promise<string[]> =>
        (await client.listTools()).tools.map((t) => t.name).filter((n) => n === 'nexus_session_open');
    return {
        client,
        offered,
        changed: (): number => changed,
        close: async (): Promise<void> => { await client.close(); await mcp.instance.close(); },
    };
}

function openLine(host: TestHost): Extract<DriverMessage, { kind: 'session-open' }> | undefined {
    const found = host.take().find((m) => m.kind === 'session-open');
    return found?.kind === 'session-open' ? found : undefined;
}

void test('nexus_session_open is offered only once server line names session-open', async () => {
    const { host, driver } = await started();
    const mcp = await connected(host.harness.start);
    try {
        assert.deepEqual(await mcp.offered(), []);
        driver.feed(line({ kind: 'server', features: ['session-open'] }));
        await settle();
        assert.deepEqual(await mcp.offered(), ['nexus_session_open']);
        assert.ok(mcp.changed() > 0);
    } finally {
        await mcp.close();
    }
});

void test('nexus_session_open normalizes name, sends session-open line, and returns receipt', async () => {
    const { host, driver } = await started();
    driver.feed(line({ kind: 'server', features: ['session-open'] }));
    const mcp = await connected(host.harness.start);
    try {
        driver.feed(line({ kind: 'send', turn: 2, prompt: 'delegate' }));
        await settle();
        host.take();

        const pending = mcp.client.callTool({
            name: 'nexus_session_open',
            arguments: { name: '  Hydrogen Pro  ', brief: 'Verify Hydrogen Pro', toolSummary: 'Open Hydrogen Pro' },
        });
        await settle();
        const sent = openLine(host);
        assert.ok(sent);
        assert.deepEqual(sent, {
            kind: 'session-open',
            turn: 2,
            nonce: sent.nonce,
            name: 'hydrogen pro',
            brief: 'Verify Hydrogen Pro',
        });
        driver.feed(line({ kind: 'bus-result', nonce: sent.nonce, receipt: 'opened session 7 ("hydrogen pro")', error: '' }));
        const res = await pending;
        assert.notEqual(res.isError, true);
        assert.deepEqual(res.content, [{ type: 'text', text: 'opened session 7 ("hydrogen pro")' }]);
    } finally {
        await mcp.close();
    }
});

void test('sessionOpenFields rejects invalid names and briefs', () => {
    assert.deepEqual(sessionOpenFields({ name: '  Test Name ', brief: '  Task  ' }), {
        name: 'test name',
        brief: 'Task',
    });
    assert.equal(typeof sessionOpenFields({ name: '   ', brief: 'Task' }), 'string');
    assert.equal(typeof sessionOpenFields({ name: 'bad‮name', brief: 'Task' }), 'string');
    assert.equal(typeof sessionOpenFields({ name: 'ok', brief: '   ' }), 'string');
    assert.equal(typeof sessionOpenFields({ name: 'ok', brief: 'Task', extra: 1 }), 'string');
});

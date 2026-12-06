// nexus_mail in the Claude driver (roadmap t-v1-mail-min): feature gating, cross-AI credential refusals,
// validation, and mail wire messages. No clock or network: runs over TestHost and InMemoryTransport.

import assert from 'node:assert/strict';
import {test} from 'node:test';

import {Client} from '@modelcontextprotocol/sdk/client/index.js';
import {InMemoryTransport} from '@modelcontextprotocol/sdk/inMemory.js';
import {ToolListChangedNotificationSchema} from '@modelcontextprotocol/sdk/types.js';

import {secretMcpServer, type HarnessStart} from '../../src/driver.js';
import {kForbiddenCredentialKeys, kMailCrossAiRefusal, mailFields, type MailBinding} from '../../src/mail.js';
import type {DriverMessage} from '../../src/protocol.js';
import {line, settle, started, type TestHost} from './host.js';

function mail(start: HarnessStart): MailBinding {
    assert.ok(start.mail);
    return start.mail;
}

async function connected(start: HarnessStart) {
    const mcp = secretMcpServer(start.askSecret, undefined, undefined, undefined, undefined, undefined, undefined,
        undefined, undefined, undefined, undefined, undefined, undefined, undefined, undefined, undefined, undefined,
        undefined, undefined, mail(start));
    const client = new Client({name: 'mail-test', version: '1'});
    let changed = 0;
    client.setNotificationHandler(ToolListChangedNotificationSchema, () => { changed++; });
    const [x, y] = InMemoryTransport.createLinkedPair();
    await mcp.instance.connect(y);
    await client.connect(x);
    const offered = async () => (await client.listTools()).tools.map(t => t.name).filter(n => n === 'nexus_mail');
    return {client, offered, changed: () => changed, close: async () => { await client.close(); await mcp.instance.close(); }};
}

function mailLine(host: TestHost): Extract<DriverMessage, {kind: 'mail'}> | undefined {
    const found = host.take().find(m => m.kind === 'mail');
    return found?.kind === 'mail' ? found : undefined;
}

void test('nexus_mail is offered only once the server line names mail', async () => {
    const {host, driver} = await started();
    const mcp = await connected(host.harness.start);
    try {
        assert.deepEqual(await mcp.offered(), []);
        driver.feed(line({kind: 'server', features: ['mail']}));
        await settle();
        assert.deepEqual(await mcp.offered(), ['nexus_mail']);
        assert.ok(mcp.changed() > 0, 'Claude is told its tool list changed');
    } finally {
        await mcp.close();
    }
});

void test('nexus_mail writes mail line and refuses cross-AI credential selectors', async () => {
    const {host, driver} = await started();
    driver.feed(line({kind: 'server', features: ['mail']}));
    const mcp = await connected(host.harness.start);
    try {
        driver.feed(line({kind: 'send', turn: 5, prompt: 'check mail'}));
        await settle();
        host.take();

        const pending = mcp.client.callTool({name: 'nexus_mail', arguments: {action: 'list', limit: 15}});
        await settle();
        const sent = mailLine(host);
        assert.ok(sent);
        assert.match(sent.nonce, /^[0-9a-f]{32}$/u);
        assert.deepEqual(sent, {kind: 'mail', turn: 5, nonce: sent.nonce, action: 'list', limit: 15});
        driver.feed(line({kind: 'bus-result', nonce: sent.nonce, receipt: 'Mailbox INBOX (0 messages)', error: ''}));
        const ok = await pending;
        assert.notEqual(ok.isError, true);
        assert.deepEqual(ok.content, [{type: 'text', text: 'Mailbox INBOX (0 messages)'}]);

        // Cross-AI credential reference refused via MCP tool call without sending anything to the server.
        const refused = await mcp.client.callTool({
            name: 'nexus_mail',
            arguments: {action: 'list', folder: 'MOX_EMMA_PASSWORD'},
        });
        assert.equal(refused.isError, true);
        assert.deepEqual(refused.content, [{type: 'text', text: kMailCrossAiRefusal}]);
        assert.equal(mailLine(host), undefined);
    } finally {
        await mcp.close();
    }
});

void test('mailFields enforces cross-AI refusal and parameter validation', () => {
    for (const key of kForbiddenCredentialKeys) {
        assert.equal(mailFields({action: 'list', [key]: 'emma'}), kMailCrossAiRefusal, key);
    }
    assert.equal(mailFields({action: 'list', folder: 'MOX_EMMA_PASSWORD'}), kMailCrossAiRefusal);
    assert.equal(mailFields({action: 'send', to: ['a@example.com'], subject: 'use MOX_ADA_PASSWORD', body: 'hi'}),
        kMailCrossAiRefusal);

    const list = mailFields({action: 'list', folder: 'Sent', limit: 10});
    if (typeof list === 'string') assert.fail(list);
    assert.deepEqual(list, {action: 'list', folder: 'Sent', limit: 10});

    const read = mailFields({action: 'read', uid: '42'});
    if (typeof read === 'string') assert.fail(read);
    assert.deepEqual(read, {action: 'read', uid: '42'});

    const send = mailFields({action: 'send', to: ['alice@example.com'], subject: 'Hi', body: 'Hello'});
    if (typeof send === 'string') assert.fail(send);
    assert.deepEqual(send, {action: 'send', to: ['alice@example.com'], subject: 'Hi', body: 'Hello'});

    const reply = mailFields({action: 'reply', uid: '42', body: 'Got it'});
    if (typeof reply === 'string') assert.fail(reply);
    assert.deepEqual(reply, {action: 'reply', uid: '42', body: 'Got it'});

    for (const bad of [
        {action: 'delete'},
        {action: 'list', limit: 0},
        {action: 'list', limit: 51},
        {action: 'read', uid: 'not-digits'},
        {action: 'send', to: ['bad <a@example.com>'], subject: 'Hi', body: 'Hello'},
        {action: 'send', to: ['a@example.com'], subject: 'Bad\r\nHeader: x', body: 'Hello'},
        {action: 'send', to: ['a@example.com'], subject: 'Hi', body: ''},
        {action: 'list', unknown: 'x'},
    ]) {
        const res = mailFields(bad);
        assert.equal(typeof res, 'string', JSON.stringify(bad));
    }
});

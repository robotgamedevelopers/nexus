// Native bus conformance alongside drivers/rpc/test_bus_cases.py. The durable store owns
// retry suppression. The driver gets one peer send per delivery, through its ordinary protocol.
import assert from 'node:assert/strict';
import {readFileSync} from 'node:fs';
import {test} from 'node:test';
import {Client} from '@modelcontextprotocol/sdk/client/index.js';
import {InMemoryTransport} from '@modelcontextprotocol/sdk/inMemory.js';

import {nativeBusTool} from '../../src/bus-sender.js';
import {nexusMcpServer} from '../../src/driver.js';
import {result} from '../fake-harness.js';
import {line, settle, started} from './host.js';

interface Call {
    tool?: string;
    args: Record<string, string | null>;
    schemaRefusal?: 'key' | 'subject';
    wire?: Record<string, string>;
    expect?: 'refused';
    receipt?: string;
    error: string;
}
interface Peer {kind: 'send'; turn: number; peer: true; prompt: string}
interface Epoch {name: string; send: Peer; deferred?: Peer; calls: Call[]; ownWake?: Call}
interface Corpus {harnesses: string[]; features: string[]; ownWakeHarnesses: string[]; epochs: Epoch[]}

const corpus = JSON.parse(readFileSync(new URL('../../../../../tests/driver/bus_cases.json', import.meta.url), 'utf8')) as Corpus;

void test('native bus delivers each peer turn once and threads replies across restart', async (t) => {
    t.mock.timers.enable({apis: ['setTimeout']});
    assert.ok(corpus.harnesses.includes('claude') && corpus.ownWakeHarnesses.includes('claude'));
    assert.ok(corpus.epochs.length >= 2);
    for (const [i, epoch] of corpus.epochs.entries()) {
        const {name, send, deferred, calls, ownWake} = epoch;
        const {host, driver} = await started(i ? {resume: 'session-1'} : {});
        driver.feed(line({kind: 'server', features: corpus.features}));
        const mcp = nexusMcpServer(host.harness.start);
        const [clientSide, serverSide] = InMemoryTransport.createLinkedPair();
        const client = new Client({name: 'bus-test', version: '1'});
        await mcp.instance.connect(serverSide);
        await client.connect(clientSide);
        const nonces = new Set<string>();
        async function call(c: Call) {
            const tool = c.tool ?? 'nexus_bus_send';
            // The SDK refuses null keys and LF before dispatch. Also call the same handler
            // directly for those inputs to check the exact refusal on an unvalidated path.
            function request() {
                if (!c.schemaRefusal) return client.callTool({name: tool, arguments: c.args});
                const start = host.harness.start;
                assert.ok(start.sendMail);
                const native = nativeBusTool(start.sendMail, undefined, start.supportsNativeMail);
                const schema = native.inputSchema as unknown as Record<string, {safeParse(v: unknown): {success: boolean}}>;
                assert.equal(schema[c.schemaRefusal]?.safeParse(c.args[c.schemaRefusal]).success, false);
                return native.handler({...c.args}, {});
            }
            const answer = request();
            await settle();
            const sends = host.take().filter(m => m.kind === 'bus-send' || m.kind === 'bus-query');
            if (c.expect === 'refused') {
                assert.deepEqual(sends, [], name);
            } else {
                assert.equal(sends.length, 1, name);
                const sent = sends[0];
                assert.ok(sent);
                assert.ok(!nonces.has(sent.nonce), name);
                nonces.add(sent.nonce);
                assert.match(sent.nonce, /^[a-f0-9]{32}$/u);
                const kind = tool === 'nexus_bus_status' ? 'bus-query' : 'bus-send';
                assert.deepEqual(sent, {kind, turn: send.turn, nonce: sent.nonce, ...c.wire ?? c.args}, name);
                driver.feed(line({kind: 'bus-result', nonce: '0'.repeat(32), receipt: 'wrong', error: ''}));
                driver.feed(line({kind: 'bus-result', nonce: sent.nonce, receipt: c.receipt, error: c.error}));
            }
            const reply = await answer;
            assert.equal(Boolean(reply.isError), Boolean(c.error), name);
            assert.deepEqual(reply.content, [{type: 'text', text: c.error || c.receipt}], name);
        }
        async function finish(turn: number) {
            host.harness.emit(result('session-1'));
            await settle();
            const output = host.take();
            assert.deepEqual(output.filter(m => m.kind === 'done').map(m => m.turn), [turn], name);
            assert.ok(!output.some(m => m.kind === 'wake' || m.kind === 'bus-send'), name);
        }
        try {
            const tools = (await client.listTools()).tools.map(m => m.name);
            for (const id of ['nexus_bus_status', 'nexus_bus_send']) assert.ok(tools.includes(id));
            assert.deepEqual(host.harness.prompts, [], name);
            driver.feed(line(send));
            await settle();
            for (const c of calls) await call(c);
            assert.deepEqual(host.harness.prompts, [send.prompt], name);
            await finish(send.turn);
            if (deferred) {
                // The server held the second arrival while the turn ran. Only done releases it.
                driver.feed(line(deferred));
                await settle();
                await finish(deferred.turn);
            }
            if (ownWake) {
                // A background turn sends on the last session before nexus has opened its wake.
                await call(ownWake);
                host.harness.emit(result('session-1'));
                await settle();
                const wakes = host.take().filter(m => m.kind === 'wake');
                assert.equal(wakes.length, 1);
                driver.feed(line({kind: 'send', turn: send.turn + 1, wake: true, prompt: wakes[0]?.prompt}));
                await settle();
                assert.deepEqual(host.take().filter(m => m.kind === 'done').map(m => m.turn), [send.turn + 1]);
            }
            assert.deepEqual(host.harness.prompts, deferred ? [send.prompt, deferred.prompt] : [send.prompt], name);
        } finally {
            await client.close();
            await mcp.instance.close();
            driver.end();
        }
    }
});

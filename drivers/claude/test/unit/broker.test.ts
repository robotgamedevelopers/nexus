// nexus_github and nexus_ssh for a walled Claude AI (src/broker.ts): listed from tools.json, bound by the server,
// and each call handed to drivers/rpc/nexus_rpc/broker_tools.py's mcp-call. The runner is a fake: no process, clock,
// socket or network.

import assert from 'node:assert/strict';
import { type spawn } from 'node:child_process';
import { EventEmitter } from 'node:events';
import { test } from 'node:test';

import { createSdkMcpServer } from '@anthropic-ai/claude-agent-sdk';
import { Client } from '@modelcontextprotocol/sdk/client/index.js';
import { InMemoryTransport } from '@modelcontextprotocol/sdk/inMemory.js';

import { brokerSpecs, brokerTools, callBroker, kBrokerPython, runBrokerOn, type BrokerContext, type BrokerRun } from '../../src/broker.js';
import { secretMcpServer } from '../../src/driver.js';
import { line, settle, started } from './host.js';

/** A driver started with `args`, told `server`, with its harness started by a first send. */
async function walled(args: Parameters<typeof started>[0], server: object) {
    const {host, driver} = await started(args);
    driver.feed(line({kind: 'server', features: [], ...server}));
    driver.feed(line({kind: 'send', turn: 1, prompt: 'a'}));
    await settle();
    return {host, driver};
}

async function listed(mcp: ReturnType<typeof secretMcpServer>): Promise<string[]> {
    const [a, b] = InMemoryTransport.createLinkedPair();
    const client = new Client({name: 'broker-list', version: '1'});
    await mcp.instance.connect(b);
    await client.connect(a);
    try {
        return (await client.listTools()).tools.map(t => t.name);
    } finally {
        await client.close();
        await mcp.instance.close();
    }
}

void test('a walled Claude AI is served nexus_github and nexus_ssh, bound by the server; the admin is not', async () => {
    const {host} = await walled({busSender: 'rowan@studio'}, {toolPrincipal: 'rowan-tools', vault: '/b/nexus-secrets', vaultContext: '/s/store'});
    const start = host.harness.start;
    const broker = start.broker;
    assert.ok(broker, 'a walled AI has the broker');
    const names = await listed(secretMcpServer(start.askSecret, undefined, undefined, undefined, undefined, undefined,
        undefined, undefined, undefined, undefined, undefined, undefined, undefined, broker));
    assert.ok(names.includes('nexus_github') && names.includes('nexus_ssh'), names.join(' '));
    assert.deepEqual(broker(), {ai: 'rowan', home: '/work', registry: ['/b/nexus-secrets', '/s/store', '/work']});

    // With no bus name the AI is logged as the server's tool principal, as the RPC drivers log theirs; with no vault
    // there is no registry, and nexus_ssh says so (broker_tools.fleet_machines).
    const quiet = await walled({}, {toolPrincipal: 'emma'});
    assert.deepEqual(quiet.host.harness.start.broker?.(), {ai: 'emma', home: '/work'});

    const admin = await walled({noSandbox: true}, {toolPrincipal: 'rowan'});
    assert.equal(admin.host.harness.start.broker, undefined);
});

void test('the tools are tools.json\'s own, and each call goes to mcp-call with its binding', async () => {
    const specs = brokerSpecs();
    assert.deepEqual(specs.map(s => s.name), ['nexus_github', 'nexus_ssh']);
    const bodies: unknown[] = [];
    const run: BrokerRun = body => {
        bodies.push(JSON.parse(body));
        return Promise.resolve({code: 0, stdout: JSON.stringify({content: [{type: 'text', text: 'Exit 0\nok'}], isError: false}),
            stderr: 'nexus broker: ai=rowan tool=nexus_ssh target=h command=run result=exit 0\n'});
    };
    const context: BrokerContext = {ai: 'rowan', home: '/work', registry: ['/b/nexus-secrets', '/s/store', '/work']};
    const mcp = createSdkMcpServer({name: 'nexus', version: '1', tools: brokerTools(() => context, run)});
    const [a, b] = InMemoryTransport.createLinkedPair();
    const client = new Client({name: 'broker-call', version: '1'});
    await mcp.instance.connect(b);
    await client.connect(a);
    try {
        const tools = (await client.listTools()).tools;
        for (const spec of specs) {
            const served = tools.find(t => t.name === spec.name);
            assert.ok(served, spec.name);
            assert.equal(served.description, spec.description);
            assert.deepEqual(Object.keys(served.inputSchema.properties ?? {}).sort(), Object.keys(spec.inputSchema.properties).sort());
            assert.deepEqual([...(served.inputSchema.required ?? [])].sort(), [...spec.inputSchema.required].sort());
        }
        const ssh = await client.callTool({name: 'nexus_ssh', arguments: {action: 'run', host: 'h', command: 'true'}});
        assert.deepEqual(ssh, {content: [{type: 'text', text: 'Exit 0\nok'}], isError: false});
        await client.callTool({name: 'nexus_github', arguments: {args: ['pr', 'list']}});
        assert.deepEqual(bodies, [
            {name: 'nexus_ssh', arguments: {action: 'run', host: 'h', command: 'true'}, ...context},
            {name: 'nexus_github', arguments: {args: ['pr', 'list']}, ...context}]);
        // The schema refuses what tools.json refuses, before any run.
        const bad = await client.callTool({name: 'nexus_ssh', arguments: {action: 'delete', host: 'h'}});
        assert.equal(bad.isError, true);
        assert.equal(bodies.length, 2);
    } finally {
        await client.close();
        await mcp.instance.close();
    }
});

void test('the broker\'s log line reaches the server log, and a failure says why', async () => {
    const logged: string[] = [];
    const log = (t: string) => { logged.push(t); };
    const context: BrokerContext = {ai: 'rowan', home: '/work'};
    const ok = await callBroker(context, 'nexus_github', {args: ['pr', 'list']}, () => Promise.resolve({code: 0,
        stdout: '{"content":[{"type":"text","text":"Exit 1\\nno"}],"isError":true}',
        stderr: 'nexus broker: ai=rowan tool=nexus_github target=github.com command=pr list result=exit 1\nnoise\n'}), log);
    assert.deepEqual(ok, {isError: true, content: [{type: 'text', text: 'Exit 1\nno'}]});
    assert.deepEqual(logged, ['nexus broker: ai=rowan tool=nexus_github target=github.com command=pr list result=exit 1\n']);

    logged.length = 0;
    const missing = await callBroker(context, 'nexus_ssh', {}, () => Promise.resolve({code: 'error', stdout: '', stderr: 'spawn ENOENT'}), log);
    assert.equal(missing.isError, true);
    assert.ok(missing.content[0]?.text.includes(kBrokerPython), missing.content[0]?.text ?? 'no text');
    assert.deepEqual(logged, ['nexus-mcp: broker nexus_ssh exit error\n']);

    const crashed = await callBroker(context, 'nexus_ssh', {}, () => Promise.resolve({code: 1, stdout: '', stderr: 'Traceback: boom\n'}), log);
    assert.match(crashed.content[0]?.text ?? '', /exit 1.*boom/);
    assert.equal((await callBroker(undefined, 'nexus_ssh', {}, () => Promise.reject(new Error('never run')), log)).isError, true);
});

void test('runBrokerOn does not kill process group 0 when child.pid is undefined and preserves split UTF-8 chunks', async () => {
    const child = Object.assign(new EventEmitter(), {
        pid: undefined as number | undefined,
        stdout: new EventEmitter(),
        stderr: new EventEmitter(),
        stdin: Object.assign(new EventEmitter(), {end: () => undefined}),
    });
    const run = runBrokerOn((() => child) as unknown as typeof spawn, 10)('{}');
    await new Promise(resolve => { setTimeout(resolve, 25); });
    const utf8 = Buffer.from('{"content":[{"type":"text","text":"café 🚀"}],"isError":false}');
    const cut = utf8.indexOf(0xf0) + 2;
    child.stdout.emit('data', utf8.subarray(0, cut));
    child.stdout.emit('data', utf8.subarray(cut));
    child.emit('close', 0, null);
    const result = await run;
    assert.equal(result.code, 0);
    assert.equal(result.stdout, utf8.toString('utf8'));
});

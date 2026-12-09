// nexus_github and nexus_ssh for a walled Claude AI (src/broker.ts): listed from tools.json, bound by the server,
// and each call handed to drivers/rpc/nexus_rpc/broker_tools.py's mcp-call. The runner is a fake: no process, clock,
// socket or network.

import assert from 'node:assert/strict';
import { test } from 'node:test';

import { createSdkMcpServer } from '@anthropic-ai/claude-agent-sdk';
import { Client } from '@modelcontextprotocol/sdk/client/index.js';
import { InMemoryTransport } from '@modelcontextprotocol/sdk/inMemory.js';

import { agentTool, agentsRoot, startAgentSweeper, kAgentSweepMs, brokerSpecs, brokerTools, callBroker, collectChunks, kBrokerPython, kResultLimit, type AgentContext, type BrokerContext, type BrokerRun } from '../../src/broker.js';
import type { LedgerArgs, LedgerAsk } from '../../src/bus-sender.js';
import { secretMcpServer } from '../../src/driver.js';
import { brokerTmps, claudeTmpOf } from '../../src/env.js';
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

    logged.length = 0;
    const truncated = await callBroker(context, 'nexus_github', {args: ['pr', 'list']},
        () => Promise.resolve({code: 0, stdout: '{"content":', stderr: '', stdoutTruncated: true}), log);
    assert.equal(truncated.isError, true);
    assert.match(truncated.content[0]?.text ?? '', new RegExp(`exceeded ${kResultLimit} bytes`));
    assert.deepEqual(logged, ['nexus-mcp: broker nexus_github output exceeded ' + String(kResultLimit) + ' bytes\n']);
});

void test('broker output preserves split multi-byte UTF-8 chunks, detects overflow, and forwards tmp dirs', async () => {
    const payload = Buffer.from(JSON.stringify({content: [{type: 'text', text: 'rocket 🚀 done'}], isError: false}), 'utf8');
    const rocketAt = payload.indexOf(Buffer.from('🚀', 'utf8'));
    assert.ok(rocketAt > 0);
    const collector = collectChunks(1024);
    collector.push(payload.subarray(0, rocketAt + 2));
    collector.push(payload.subarray(rocketAt + 2));
    const reassembled = collector.done();
    assert.equal(reassembled.truncated, false);
    assert.equal((JSON.parse(reassembled.text) as {content: {text: string}[]}).content[0]?.text, 'rocket 🚀 done');

    const capped = collectChunks(5);
    capped.push(Buffer.from('abcdef', 'utf8'));
    assert.deepEqual(capped.done(), {text: 'abcde', truncated: true});

    const bodies: unknown[] = [];
    const context: BrokerContext = {ai: 'emma', home: '/w', tmp: brokerTmps('/var/folders/ai', '/var/folders/ai/nx-1')};
    assert.deepEqual(context.tmp, ['/var/folders/ai/nx-1', '/var/folders/ai', claudeTmpOf('/var/folders/ai')]);
    await callBroker(context, 'nexus_ssh', {action: 'copy_to', host: 'h', path: 'a', remote: 'b'}, body => {
        bodies.push(JSON.parse(body));
        return Promise.resolve({code: 0, stdout: JSON.stringify({content: [{type: 'text', text: 'ok'}], isError: false}), stderr: ''});
    });
    assert.deepEqual(bodies, [{
        name: 'nexus_ssh',
        arguments: {action: 'copy_to', host: 'h', path: 'a', remote: 'b'},
        ai: 'emma',
        home: '/w',
        registry: null,
        tmp: context.tmp,
    }]);
});

void test('unfinished nexus_ssh jobs are declared on the ledger and released when wait sees completion', async () => {
    const context: BrokerContext = {ai: 'rowan', home: '/work'};
    const job = '0123456789abcdef';
    const ledgerCalls: LedgerArgs[] = [];
    const ledger: LedgerAsk = args => {
        ledgerCalls.push(args);
        if (args.action === 'declare') return Promise.resolve({receipt: `Declared own-4: ${args.what ?? ''}`, error: ''});
        if (args.action === 'list') {
            return Promise.resolve({
                receipt: `[nexus: your ledger]\nWhat you left running:\n- own-9: nexus_ssh job ${job} on b1: long run (declared 2026-12-06T00:00:00Z).`,
                error: '',
            });
        }
        return Promise.resolve({receipt: `Released ${args.id ?? ''}.`, error: ''});
    };
    let nextReply = {
        content: [{type: 'text', text: `Still running on b1 as job ${job}: timed out. Wait for it with nexus_ssh action wait, host b1, job ${job}.`}],
        isError: false,
    } as Record<string, unknown>;
    const run: BrokerRun = () => Promise.resolve({code: 0, stdout: JSON.stringify(nextReply), stderr: ''});
    const tools = brokerTools(() => context, run, ledger);
    const sshTool = tools[1];
    assert.ok(sshTool);

    await sshTool.handler({action: 'run', host: 'b1', command: 'echo hi\n\x07  ' + 'a'.repeat(200)}, {});
    assert.equal(ledgerCalls.length, 1);
    const firstCall = ledgerCalls[0];
    assert.ok(firstCall);
    assert.equal(firstCall.action, 'declare');
    assert.equal(firstCall.how_to_stop, `nexus_ssh action wait, host b1, job ${job}`);
    assert.ok((firstCall.what?.length ?? 0) <= 180);
    assert.ok(firstCall.what?.startsWith(`nexus_ssh job ${job} on b1: echo hi `));

    // Transport failure on wait (jobCompleted: false) or still-running wait does not release.
    nextReply = {content: [{type: 'text', text: 'Exit 255\nssh: refused'}], isError: true, jobCompleted: false};
    const failedSsh = await sshTool.handler({action: 'wait', host: 'b1', job}, {});
    assert.equal('jobCompleted' in failedSsh, false);
    assert.equal(ledgerCalls.length, 1);

    // Wait observing completion releases from in-memory map without calling list.
    nextReply = {content: [{type: 'text', text: 'Exit 1\nfail'}], isError: true, jobCompleted: true};
    await sshTool.handler({action: 'wait', host: 'b1', job}, {});
    assert.deepEqual(ledgerCalls[1], {action: 'release', id: 'own-4'});

    // Fresh driver instance (empty map) falls back to list and releases matching own-<n>.
    ledgerCalls.length = 0;
    const freshSshTool = brokerTools(() => context, run, ledger)[1];
    assert.ok(freshSshTool);
    nextReply = {content: [{type: 'text', text: 'Exit 0\nok'}], isError: false};
    await freshSshTool.handler({action: 'wait', host: 'b1', job}, {});
    assert.deepEqual(ledgerCalls, [{action: 'list'}, {action: 'release', id: 'own-9'}]);

    // Ledger exceptions are ignored and never fail nexus_ssh.
    const brokenLedger: LedgerAsk = () => Promise.reject(new Error('ledger down'));
    const brokenSsh = brokerTools(() => context, () => Promise.resolve({
        code: 0,
        stdout: JSON.stringify({content: [{type: 'text', text: `Running on b1 as job ${job}. Wait for it with nexus_ssh action wait, host b1, job ${job}.`}], isError: false}),
        stderr: '',
    }), brokenLedger)[1];
    assert.ok(brokenSsh);
    const ok = await brokenSsh.handler({action: 'run', host: 'b1', command: 'true'}, {});
    assert.equal(ok.isError, false);
});

// nexus_agent (drivers/rpc/nexus_rpc/agent_tool.py): every Claude AI has it, the admin too, bound by the server with
// whether the AI is the admin (its --no-sandbox), never by the AI; each call goes to agent_tool's mcp-call.
void test('nexus_agent is every AI\'s, the admin\'s too, with the admin flag from the server', async () => {
    const {host} = await walled({busSender: 'aurora@studio'}, {toolPrincipal: 'aurora', vault: '/b/nexus-secrets', vaultContext: '/s/store'});
    assert.deepEqual(host.harness.start.agent?.(), {ai: 'aurora', home: '/work', admin: false, registry: ['/b/nexus-secrets', '/s/store', '/work']});
    const admin = await walled({noSandbox: true}, {toolPrincipal: 'rowan'});
    assert.deepEqual(admin.host.harness.start.agent?.(), {ai: 'rowan', home: '/work', admin: true});
    const names = await listed(secretMcpServer(admin.host.harness.start.askSecret, undefined, undefined, undefined, undefined,
        undefined, undefined, undefined, undefined, undefined, undefined, undefined, undefined, undefined, undefined,
        undefined, undefined, undefined, undefined, undefined, undefined, admin.host.harness.start.agent));
    assert.ok(names.includes('nexus_agent'), names.join(' '));

    const bodies: unknown[] = [];
    const run: BrokerRun = body => {
        bodies.push(JSON.parse(body));
        return Promise.resolve({code: 0, stdout: JSON.stringify({content: [{type: 'text', text: 'Spawned child a-000000000001.'}], isError: false}), stderr: ''});
    };
    const context: AgentContext = {ai: 'rowan', home: '/work', admin: true};
    const mcp = createSdkMcpServer({name: 'nexus', version: '1', tools: [agentTool(() => context, run)]});
    const [a, b] = InMemoryTransport.createLinkedPair();
    const client = new Client({name: 'agent-call', version: '1'});
    await mcp.instance.connect(b);
    await client.connect(a);
    try {
        const args = {action: 'spawn', harness: 'claude', model: 'opus', effort: 'high', prompt: 'p', host: 'amd-1'};
        const answer = await client.callTool({name: 'nexus_agent', arguments: args});
        assert.deepEqual(answer, {content: [{type: 'text', text: 'Spawned child a-000000000001.'}], isError: false});
        assert.deepEqual(bodies, [{name: 'nexus_agent', arguments: args, ai: 'rowan', home: '/work', registry: null, admin: true}]);
        const bad = await client.callTool({name: 'nexus_agent', arguments: {action: 'spawn', harness: 'gemini'}});
        assert.equal(bad.isError, true);
        assert.equal(bodies.length, 1, 'the schema refuses an unknown harness before any run');
    } finally {
        await client.close();
        await mcp.instance.close();
    }
    const failed = agentTool(() => context, () => Promise.resolve({code: 'error', stdout: '', stderr: 'spawn ENOENT'}));
    const result = await failed.handler({action: 'list'}, {});
    assert.equal(result.isError, true);
    assert.match(JSON.stringify(result.content), /RPC driver runtime is not at/);
});

// nexus_agent's sweeper (agent_run.py sweep): only with the server's own vault binding, once per server directory, now
// and every ten minutes; a fake spawner and timer, no process or clock.
void test('the agent sweeper runs from the server binding only, once per directory, now and every ten minutes', () => {
    assert.equal(agentsRoot({ai: 'a', home: '/w', admin: false}), undefined);
    assert.equal(agentsRoot({ai: 'a', home: '/w', admin: false, registry: ['/b/nexus-secrets', '/elsewhere/s']}), undefined);
    const context: AgentContext = {ai: 'a', home: '/w', admin: false, registry: ['/h', '/srv/.nexus/server/vault/a/slot']};
    assert.equal(agentsRoot(context), '/srv/.nexus/server/agents');
    const swept: string[] = [];
    const timers: number[] = [];
    startAgentSweeper(() => context, root => { swept.push(root); }, (run, ms) => { timers.push(ms); run(); });
    startAgentSweeper(() => context, root => { swept.push(root); }, (run, ms) => { timers.push(ms); run(); });
    assert.deepEqual(swept, ['/srv/.nexus/server/agents', '/srv/.nexus/server/agents']);
    assert.deepEqual(timers, [kAgentSweepMs]);
});

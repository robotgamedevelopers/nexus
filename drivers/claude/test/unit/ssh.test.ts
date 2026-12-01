// nexus_ssh for a Claude AI (src/ssh.ts): served beside nexus_registry on the conversation's vault binding, and run by
// the nexus-secrets helper (tools/secrets/ssh.go), whose own tests hold what ssh and scp run and what is refused.

import assert from 'node:assert/strict';
import { test } from 'node:test';

import { Client } from '@modelcontextprotocol/sdk/client/index.js';
import { InMemoryTransport } from '@modelcontextprotocol/sdk/inMemory.js';

import { secretMcpServer } from '../../src/driver.js';
import { kSshDescription, sshTool, type HelperCall } from '../../src/ssh.js';
import { helperEnv, helperWait } from '../../src/tool-helper.js';
import type { VaultContext } from '../../src/vault.js';

type SshArgs = Parameters<ReturnType<typeof sshTool>['handler']>[0];

const kVault: VaultContext = {helper: '/srv/bin/nexus-secrets', store: '/srv/vault/stella/work', project: '/Users/stella/work'};

async function listed(vault?: () => VaultContext | undefined): Promise<string[]> {
    const mcp = secretMcpServer(() => Promise.resolve(''), undefined, undefined, undefined, undefined, undefined, undefined,
        undefined, vault);
    const [a, b] = InMemoryTransport.createLinkedPair();
    const client = new Client({name: 'ssh-test', version: '1'});
    try {
        await mcp.instance.connect(b);
        await client.connect(a);
        return (await client.listTools()).tools.map(t => t.name);
    } finally {
        await client.close();
        await mcp.instance.close();
    }
}

void test('a Claude AI with a vault binding is served nexus_ssh beside nexus_registry, as the rpc driver serves it', async () => {
    const names = await listed(() => kVault);
    assert.ok(names.includes('nexus_ssh'), names.join(' '));
    assert.ok(names.includes('nexus_registry'));
    assert.ok(!(await listed()).includes('nexus_ssh'), 'no vault binding, no fleet to name: no tool');
    assert.match(kSshDescription, /fleet machine by its ssh name \(run\)/u);
    // How bench work is done is in the tool itself: a directory as a tar, long work detached, a script with ssh_here.
    for (const said of [/tar czf/u, /nohup sh -c/u, /tail -n 50/u, /calibration\/bench\.sh/u, /ssh_here/u]) assert.match(kSshDescription, said);
});

void test('a call goes to the vault helper as its ssh action, with the store and the home from the driver, never the AI', async () => {
    const calls: unknown[][] = [];
    const call: HelperCall = (helper, args, ...context) => {
        calls.push([helper, args, ...context]);
        return Promise.resolve({isError: false, content: [{type: 'text' as const, text: 'Exit 0\nup'}]});
    };
    const ssh = sshTool(() => kVault, call);
    const run = {action: 'run', host: 'hetzner2', command: 'calibration/bench.sh gate hetzner2 go 1 /tmp/c', ssh_here: true} as SshArgs;
    assert.deepEqual(await ssh.handler(run, {}), {isError: false, content: [{type: 'text', text: 'Exit 0\nup'}]});
    const copy = {action: 'copy_from', host: 'mini-m5', path: 'got.txt', remote: '/tmp/r'} as SshArgs;
    await ssh.handler(copy, {});
    assert.deepEqual(calls, [
        ['/srv/bin/nexus-secrets', {action: 'ssh', ssh: run}, '/srv/vault/stella/work', '/Users/stella/work'],
        ['/srv/bin/nexus-secrets', {action: 'ssh', ssh: copy}, '/srv/vault/stella/work', '/Users/stella/work'],
    ]);
    const unbound = await sshTool(() => undefined, call).handler(run, {});
    assert.equal(unbound.isError, true);
    assert.equal(calls.length, 2);
});

void test('the helper gets the ssh agent for nexus_ssh alone, and as long a wait as the command it runs', () => {
    const env = {SSH_AUTH_SOCK: '/tmp/agent.sock', HOME: '/Users/server', ANTHROPIC_API_KEY: 'sk-never'};
    assert.deepEqual(helperEnv('/srv/bin/nexus-secrets', 'ssh', env), {SSH_AUTH_SOCK: '/tmp/agent.sock'});
    assert.deepEqual(helperEnv('/srv/bin/nexus-secrets', 'exec', env), {});
    assert.deepEqual(helperEnv('/srv/bin/nexus-sprint', 'ssh', env), {});
    assert.deepEqual(helperEnv('/srv/bin/nexus-secrets', 'ssh', {}), {});
    assert.equal(helperWait('/srv/bin/nexus-secrets', 'ssh'), 615);
});

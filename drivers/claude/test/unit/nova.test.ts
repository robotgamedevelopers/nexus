// nexus_fleet, nexus_sandbox and nexus_go_cache_clean (src/nova.ts) with a fake runner: no process, clock or network.
// Each case fails if its mapping is planted wrong.

import assert from 'node:assert/strict';
import { test } from 'node:test';

import { callNova, novaArgv, type NovaName, type NovaRun } from '../../src/nova.js';

const kHelper = '/srv/nexus/bin/nexus-nova', kWall = '/srv/nexus/bin/nexus-sandbox';

function fake(code: number | string, lines: string[]) {
    const calls: {argv: string[]; body: unknown}[] = [];
    const run: NovaRun = async (argv, body, line) => {
        calls.push({argv, body: JSON.parse(body)});
        for (const l of lines) await line(l);
        return {code, text: lines.map(l => l + '\n').join('')};
    };
    return {run, calls};
}

async function call(name: NovaName, args: unknown, code: number | string = 0, lines = ['ok'], extra?: object) {
    const {run, calls} = fake(code, lines);
    const logged: string[] = [];
    const result = await callNova({helper: kHelper, sandbox: kWall}, name, args, extra, run, text => logged.push(text));
    return {result, calls, logged};
}

void test('each tool runs its nexus-nova tool with the arguments as given', async () => {
    for (const [name, args, argv] of [
        ['nexus_fleet', {action: 'health', args: ['--check', '--', '-l', 'hetzner2']}, [kHelper, 'mcp-call', 'fleet']],
        ['nexus_sandbox', {action: 'run', read: ['/r'], netDeny: true, argv: ['/bin/true']}, [kHelper, 'mcp-call', 'sandbox', kWall]],
        ['nexus_go_cache_clean', {action: 'dry-run', cache: '/c/go-build'}, [kHelper, 'mcp-call', 'go-cache-clean']],
    ] as const) {
        const {result, calls} = await call(name, args);
        assert.deepEqual(calls, [{argv, body: args}]);
        assert.deepEqual(result, {isError: false, content: [{type: 'text', text: 'Exit 0\nok\n'}]});
    }
    assert.deepEqual(novaArgv({helper: kHelper}, 'nexus_sandbox'), [kHelper, 'mcp-call', 'sandbox']);
});

void test('the command exit and message pass through, and the log line holds no argument', async () => {
    for (const [code, line] of [[1, 'nova-fleet: health: ansible-playbook exit 2'], [125, 'SANDBOX REFUSED landlock'], ['SIGKILL', '']] as const) {
        const {result, logged} = await call('nexus_fleet', {action: 'health', args: ['hunter2']}, code, [line]);
        assert.equal(result.isError, true);
        assert.equal(result.content[0]?.text, `Exit ${code}\n${line}\n`);
        assert.deepEqual(logged, [`nexus-mcp: nexus-nova fleet health exit ${code}\n`]);
    }
});

void test('output streams as progress notifications on the caller\'s token, and not without one', async () => {
    const sent: unknown[] = [];
    const sendNotification = (n: unknown) => { sent.push(n); return Promise.resolve(); };
    await call('nexus_fleet', {action: 'up'}, 0, ['PLAY [join]', 'PLAY RECAP'], {_meta: {progressToken: 't1'}, sendNotification});
    assert.deepEqual(sent, [
        {method: 'notifications/progress', params: {progressToken: 't1', progress: 1, message: 'PLAY [join]'}},
        {method: 'notifications/progress', params: {progressToken: 't1', progress: 2, message: 'PLAY RECAP'}}]);
    sent.length = 0;
    await call('nexus_fleet', {action: 'up'}, 0, ['PLAY [join]'], {sendNotification});
    assert.deepEqual(sent, []);
});

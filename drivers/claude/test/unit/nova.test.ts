// nexus_fleet, nexus_sandbox and nexus_go_cache_clean (src/nova.ts) with a fake runner: no process, clock or network.
// Each case fails if its mapping is planted wrong.

import assert from 'node:assert/strict';
import { test } from 'node:test';

import { type spawn } from 'node:child_process';
import { EventEmitter } from 'node:events';

import { servedLever, servedWait } from '../../src/served.js';
import { callNova, kNovaKeep, kNovaLinesQueued, novaArgv, runNovaOn, type NovaName, type NovaRun } from '../../src/nova.js';
import { line, started } from './host.js';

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

void test('nexus_fleet tells the helper the admin mark and the AI\'s grants from the server, never from the AI', async () => {
    const server = {kind: 'server', features: [], nova: kHelper, fleetConfig: '/srv/nexus/bin/nexus-config',
        fleetStore: '/srv/nexus/server/fleet-config', toolPrincipal: 'stella'};
    for (const [args, fleet] of [
        [{}, ['/srv/nexus/server/fleet-config', 'stella']],
        [{noSandbox: true}, ['--admin', '/srv/nexus/server/fleet-config', 'stella']],
    ] as const) {
        const {host, driver} = await started(args);
        driver.feed(line(server));
        const context = host.harness.start.nova?.() ?? {helper: ''};
        assert.deepEqual(context, {helper: kHelper, fleet});
        assert.deepEqual(novaArgv(context, 'nexus_fleet'), [kHelper, 'mcp-call', 'fleet', ...fleet]);
        assert.deepEqual(novaArgv(context, 'nexus_go_cache_clean'), [kHelper, 'mcp-call', 'go-cache-clean']);
    }
    // No fleet binding and no admin mark: the helper gets no context, and runs only the read-only calls.
    const {host, driver} = await started();
    driver.feed(line({kind: 'server', features: [], nova: kHelper}));
    assert.deepEqual(host.harness.start.nova?.(), {helper: kHelper});
    assert.deepEqual(novaArgv({helper: kHelper}, 'nexus_fleet'), [kHelper, 'mcp-call', 'fleet']);
});

// t-fa-sandbox-probe (Aurora): nexus_sandbox's helper is given the AI's work directory after the sandbox, so a run that
// names no directory runs there, read only (tools/nova main.go), never in the server's directory, which it refused.
void test('nexus_sandbox tells the helper the AI\'s work directory from the driver\'s --cwd', async () => {
    const {host, driver} = await started();
    driver.feed(line({kind: 'server', features: [], nova: kHelper, sandbox: kWall}));
    const context = host.harness.start.nova?.() ?? {helper: ''};
    assert.deepEqual(context, {helper: kHelper, sandbox: kWall, workDir: '/work'});
    assert.deepEqual(novaArgv(context, 'nexus_sandbox'), [kHelper, 'mcp-call', 'sandbox', kWall, '/work']);
    assert.deepEqual(novaArgv(context, 'nexus_fleet'), [kHelper, 'mcp-call', 'fleet']);
    // With no packaged sandbox there is no sandbox context at all, the work directory included.
    assert.deepEqual(novaArgv({helper: kHelper, workDir: '/work'}, 'nexus_sandbox'), [kHelper, 'mcp-call', 'sandbox']);
});

/** A child process in memory: what runNovaOn reads from it is what the test emits on its streams. */
function fakeChild() {
    const child = Object.assign(new EventEmitter(), {
        pid: 1,
        stdout: new EventEmitter(),
        stderr: new EventEmitter(),
        stdin: Object.assign(new EventEmitter(), {end: () => undefined}),
    });
    return {child, start: (() => child) as unknown as typeof spawn};
}

void test('a flood of output lines holds a bounded number waiting to stream; the result still has the output\'s end', async () => {
    const {child, start} = fakeChild();
    let release: () => void = () => undefined;
    const held = new Promise<void>(resolve => { release = resolve; });
    const streamed: string[] = [];
    const run = runNovaOn(start)(['/bin/nexus-nova'], '{}', async (text) => { streamed.push(text); await held; }, 1000);
    const lines = 50000;
    for (let i = 0; i < lines; i += 1000) {
        child.stdout.emit('data', Buffer.from(Array.from({length: 1000}, (_, j) => `line ${i + j}`).join('\n') + '\n'));
    }
    child.emit('close', 0, null);
    release();
    const {code, text} = await run;
    assert.equal(code, 0);
    assert.ok(streamed.length <= kNovaLinesQueued + 1, `${streamed.length} lines streamed, past the bound`);
    assert.equal(streamed[0], 'line 0');
    assert.match(streamed.at(-1) ?? '', /^\[\d+ lines not streamed: the result holds the output's end\]$/);
    assert.ok(text.endsWith(`line ${lines - 1}\n`));
});

void test('output with no line end streams in pieces, never held whole', async () => {
    const {child, start} = fakeChild();
    const streamed: string[] = [];
    const run = runNovaOn(start)(['/bin/nexus-nova'], '{}', (text) => { streamed.push(text); return Promise.resolve(); }, 1000);
    for (let i = 0; i < 64; i++) child.stderr.emit('data', Buffer.from('x'.repeat(16384)));
    child.emit('close', 0, null);
    await run;
    assert.ok(streamed.length >= 2 && streamed.every(s => s.length <= kNovaKeep), `${streamed.length} pieces`);
    assert.equal(streamed.join('').length, 64 * 16384);
});

// The AI's own timeoutSeconds (roadmap t-fh-own-timeout): the driver's, never the helper's.
void test('timeoutSeconds is the driver\'s: the default or the AI\'s own reaches the runner and never the helper', async () => {
    for (const name of ['nexus_fleet', 'nexus_sandbox', 'nexus_go_cache_clean'] as const) {
        const policy = servedLever('nexus_fleet');
        assert.deepEqual(servedLever(name), policy);
        assert.equal(servedWait(name, {}), policy.default + policy.margin);
        assert.equal(servedWait(name, {timeoutSeconds: policy.default + 1}), policy.default + policy.margin + 1);
        const seen: number[] = [];
        const bodies: unknown[] = [];
        const run: NovaRun = (_argv, body, _line, timeoutMs) => { seen.push(timeoutMs); bodies.push(JSON.parse(body)); return Promise.resolve({code: 0, text: 'ok\n'}); };
        const year = 365 * 24 * 3600;
        const args = {action: 'x', timeoutSeconds: year};
        await callNova({helper: kHelper, sandbox: kWall}, name, args, undefined, run, () => undefined);
        await callNova({helper: kHelper, sandbox: kWall}, name, {action: 'x'}, undefined, run, () => undefined);
        assert.deepEqual(seen, [year * 1000, servedLever(name).default * 1000], name);
        assert.deepEqual(bodies, [{action: 'x'}, {action: 'x'}], name);
        assert.equal(args.timeoutSeconds, year, 'the caller\'s arguments are not changed');
    }
});

void test('a timeoutSeconds that is no whole number from 1 up is refused before the helper runs; no ceiling', async () => {
    for (const bad of [0, -1, 1.5, '60', true]) {
        const {result, calls} = await call('nexus_fleet', {action: 'x', timeoutSeconds: bad});
        assert.equal(result.isError, true, String(bad));
        assert.equal(calls.length, 0, String(bad));
        assert.match(result.content[0]?.text ?? '', /whole number of seconds, 1 or more \(any length you want; there is no upper limit\)/);
    }
});

void test('a call that ran out is ended and says so, with the limit it had and how to ask for more', async () => {
    const {child, start} = fakeChild();
    const killed: number[] = [];
    let fire: () => void = () => undefined;
    const timers = {set: (f: () => void) => { fire = f; return undefined; }, kill: (group: number) => { killed.push(group); }};
    const running = runNovaOn(start, timers)(['/bin/nexus-nova'], '{}', () => Promise.resolve(), 120000);
    child.stdout.emit('data', Buffer.from('PLAY [join]\n'));
    fire();
    child.emit('close', null, 'SIGKILL');
    const ended = await running;
    assert.deepEqual(killed, [-1]);
    assert.equal(ended.code, 'timeout');
    const run: NovaRun = () => Promise.resolve(ended);
    const result = await callNova({helper: kHelper}, 'nexus_fleet', {action: 'up', timeoutSeconds: 120}, undefined, run, () => undefined);
    const text = result.content[0]?.text ?? '';
    assert.equal(result.isError, true);
    assert.match(text, /^Exit timeout\nTimed out after 120 s \(the limit\), killed: nexus-nova fleet was ended when its timeoutSeconds ran out\./);
    assert.match(text, /no upper limit/);
    assert.ok(text.endsWith('PLAY [join]\n'));
});

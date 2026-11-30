// nexus_sprint (src/sprint.ts): the server's binding makes the tool call nexus-sprint as the calling AI, with the
// request as given, and nova-sprint's refusal comes back as it was written. The helper is a fake: a script in a
// temporary directory that records its arguments and standard input and answers as it is told.

import assert from 'node:assert/strict';
import {chmod, mkdtemp, readFile, rm, writeFile} from 'node:fs/promises';
import {tmpdir} from 'node:os';
import {join} from 'node:path';
import { test } from 'node:test';

import { Client } from '@modelcontextprotocol/sdk/client/index.js';
import { InMemoryTransport } from '@modelcontextprotocol/sdk/inMemory.js';

import { secretMcpServer } from '../../src/driver.js';
import { decodeServerLine } from '../../src/protocol.js';
import { sprintContext } from '../../src/sprint.js';
import { startedLines } from '../../src/tool-helper.js';
import { line, started } from './host.js';

// The fake nexus-sprint: its argv and stdin to files beside it; exit and text from the request's first arg.
const kFake = `#!/bin/sh
here=$(dirname "$0")
printf '%s\\n' "$@" > "$here/argv"
cat > "$here/stdin"
echo 'SECRETS EXEC STARTING as=studio keys=3 cmd=nova-sprint' >&2
case "$(cat "$here/stdin")" in
*'"refuse"'*) echo 'SPRINT REFUSED take: not dealt to this row' >&2; echo 'nova-sprint exited 1' >&2; exit 1 ;;
esac
echo 'TAKEN c1@2'
`;

async function fakeHelper(): Promise<{dir: string; helper: string}> {
    const dir = await mkdtemp(join(tmpdir(), 'nx-sprint-'));
    const helper = join(dir, 'nexus-sprint');
    await writeFile(helper, kFake);
    await chmod(helper, 0o755);
    return {dir, helper};
}

void test('nexus_sprint calls nexus-sprint as the bound AI and passes a refusal through', async () => {
    const {host, driver} = await started();
    const start = host.harness.start;
    const mcp = secretMcpServer(start.askSecret, undefined, undefined, undefined, undefined, undefined, undefined, undefined,
        undefined, undefined, undefined, start.sprint);
    const [a, b] = InMemoryTransport.createLinkedPair();
    const client = new Client({name: 'sprint-test', version: '1'});
    const {dir, helper} = await fakeHelper();
    try {
        await mcp.instance.connect(b);
        await client.connect(a);
        assert.ok((await client.listTools()).tools.some(t => t.name === 'nexus_sprint'));
        const take = (args: string[]) => client.callTool({name: 'nexus_sprint', arguments: {action: 'take', args}});
        const unbound = await take(['c1@2']);
        assert.equal(unbound.isError, true);
        assert.match(JSON.stringify(unbound.content), /no sprint/);

        driver.feed(line({kind: 'server', features: [], toolPrincipal: 'stella', sprint: helper, sprintServices: '/srv/services.json'}));
        const ok = await take(['c1@2', '--json']);
        assert.equal(ok.isError, false);
        assert.match(JSON.stringify(ok.content), /TAKEN c1@2/);
        assert.deepEqual((await readFile(join(dir, 'argv'), 'utf8')).trim().split('\n'), ['mcp-call', 'stella', '/srv/services.json', '/work']);
        assert.deepEqual(JSON.parse(await readFile(join(dir, 'stdin'), 'utf8')), {action: 'take', args: ['c1@2', '--json']});

        const refused = await take(['refuse']);
        assert.equal(refused.isError, true);
        assert.match(JSON.stringify(refused.content), /SPRINT REFUSED take: not dealt to this row/);
        assert.match(JSON.stringify(refused.content), /nova-sprint exited 1/);
        // nova-secrets exec's own line never reaches the AI.
        assert.doesNotMatch(JSON.stringify(refused.content), /SECRETS EXEC/);
        assert.doesNotMatch(JSON.stringify(ok.content), /SECRETS EXEC/);

        // The work board's verbs, exactly as nova-sprint gives them, pass as written.
        for (const [action, args] of [['work add', ['a title', '--note', 'text', '--for', 'kim']], ['work next', []],
            ['work done', ['w1', '--result', 'one line']], ['work block', ['w1', '--on', 'a key']], ['work unblock', ['w1']],
            ['work list', ['--blocked', '--all']], ['work drop', ['w1', '--reason', 'why']], ['work renew', ['w1']]] as const) {
            const res = await client.callTool({name: 'nexus_sprint', arguments: {action, args: [...args]}});
            assert.equal(res.isError, false, action);
            assert.deepEqual(JSON.parse(await readFile(join(dir, 'stdin'), 'utf8')), {action, args: [...args]});
        }

        const multi = await client.callTool({name: 'nexus_sprint', arguments: {action: 'stream add', args: ['s', '--repo', 'o/r']}});
        assert.equal(multi.isError, false);
        assert.deepEqual(JSON.parse(await readFile(join(dir, 'stdin'), 'utf8')), {action: 'stream add', args: ['s', '--repo', 'o/r']});
        for (const action of ['run', 'worker', 'dash', 'run x', 'Take', 'take --as']) {
            const refused = await client.callTool({name: 'nexus_sprint', arguments: {action}});
            assert.equal(refused.isError, true, action);
        }
        // A verb nova-sprint adds later (work add) passes with no change here.
        const work = await client.callTool({name: 'nexus_sprint', arguments: {action: 'work add', args: ['--title', 't']}});
        assert.equal(work.isError, false);
        assert.deepEqual(JSON.parse(await readFile(join(dir, 'stdin'), 'utf8')), {action: 'work add', args: ['--title', 't']});
    } finally {
        await client.close();
        await mcp.instance.close();
        await rm(dir, {recursive: true, force: true});
    }
});

void test('a server line with half a sprint binding, or a relative one, is refused', () => {
    for (const bad of [{sprint: '/b/nexus-sprint'}, {sprintServices: '/s.json'}, {sprint: 'nexus-sprint', sprintServices: '/s.json'}]) {
        const parsed = decodeServerLine(new TextEncoder().encode(JSON.stringify({kind: 'server', features: [], ...bad})));
        assert.ok('error' in parsed && parsed.error.includes('sprint configuration'), JSON.stringify(parsed));
    }
    const good = decodeServerLine(new TextEncoder().encode(JSON.stringify({kind: 'server', features: [], sprint: '/b/nexus-sprint', sprintServices: '/s.json'})));
    assert.ok('message' in good && good.message.kind === 'server' && good.message.sprint === '/b/nexus-sprint', JSON.stringify(good));
});

void test('the context is the driver\'s: the admin mark first, then the AI, the services file and the AI\'s directory', () => {
    assert.deepEqual(sprintContext({helper: '/h', principal: 'emma', services: '/s.json', project: '/w/emma'}), ['emma', '/s.json', '/w/emma']);
    assert.deepEqual(sprintContext({helper: '/h', principal: 'rowan', services: '/s.json', project: '/w/rowan', admin: true}),
        ['--admin', 'rowan', '/s.json', '/w/rowan']);
});

void test('the admin\'s driver gives nexus-sprint the admin mark', async () => {
    const {host, driver} = await started({noSandbox: true});
    driver.feed(line({kind: 'server', features: [], toolPrincipal: 'rowan', sprint: '/b/nexus-sprint', sprintServices: '/s.json'}));
    const context = host.harness.start.sprint?.();
    assert.deepEqual(context && sprintContext(context), ['--admin', 'rowan', '/s.json', '/work']);
});

void test('nova-secrets exec\'s line goes to the server log with the helper\'s name, and the rest stays', () => {
    const logged: string[] = [];
    const rest = startedLines('/b/nexus-sprint', 'SECRETS EXEC STARTING as=studio keys=3 cmd=nova-sprint\nSPRINT REFUSED take: no\n', l => logged.push(l));
    assert.equal(rest, 'SPRINT REFUSED take: no\n');
    assert.deepEqual(logged, ['nexus-mcp: nexus-sprint SECRETS EXEC STARTING as=studio keys=3 cmd=nova-sprint']);
    assert.equal(startedLines('/b/x', 'plain\n', () => assert.fail('logged')), 'plain\n');
});

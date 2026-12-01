// The shared tool cases (tests/driver/tool_cases.json), answered by the Claude driver: each tool is served, its schema
// takes the case's arguments, and the helper gets them as given with the server's binding as its context.
// drivers/rpc/test_tool_cases.py answers the same cases for Codex, Antigravity, Grok and Muse. The helper is a fake: a
// script in a temporary directory that records its arguments and standard input.

import assert from 'node:assert/strict';
import {chmod, mkdtemp, readFile, rm, writeFile} from 'node:fs/promises';
import {readFileSync} from 'node:fs';
import {tmpdir} from 'node:os';
import {join} from 'node:path';
import {test} from 'node:test';

import {Client} from '@modelcontextprotocol/sdk/client/index.js';
import {InMemoryTransport} from '@modelcontextprotocol/sdk/inMemory.js';

import {secretMcpServer} from '../../src/driver.js';

interface Case {name: string; tool: string; arguments: Record<string, unknown>; context: string[]; sent?: Record<string, unknown>}
interface Corpus {binding: {ai: string; reserve: string; vault: string; services: string; fleet: string}; cases: Case[]}

// From dist/test/unit to the repository's root.
const kCorpus = JSON.parse(readFileSync(new URL('../../../../../tests/driver/tool_cases.json', import.meta.url), 'utf8')) as Corpus;

const kFake = `#!/bin/sh
here=$(dirname "$0")
printf '%s\\n' "$@" > "$here/argv"
cat > "$here/stdin"
echo ok
`;

void test('every shared tool case is served, taken by its schema and sent to the helper as given', async () => {
    const dir = await mkdtemp(join(tmpdir(), 'nx-cases-'));
    const helper = join(dir, 'nexus-helper');
    await writeFile(helper, kFake);
    await chmod(helper, 0o755);
    const project = '/w/aurora';
    const b = kCorpus.binding;
    const mcp = secretMcpServer(() => Promise.resolve('unused'), undefined, undefined, undefined, undefined, undefined,
        () => ({helper, store: b.reserve, principal: b.ai, project}), () => helper,
        () => ({helper, store: b.vault, project}), undefined, undefined,
        () => ({helper, principal: b.ai, services: b.services, project}),
        () => ({helper, fleet: [b.fleet, b.ai]}));
    const client = new Client({name: 'tool-cases', version: '1'});
    const [x, y] = InMemoryTransport.createLinkedPair();
    try {
        await mcp.instance.connect(y);
        await client.connect(x);
        const served = new Set((await client.listTools()).tools.map(t => t.name));
        for (const c of kCorpus.cases) {
            assert.ok(served.has(c.tool), `${c.name}: not served`);
            const result = await client.callTool({name: c.tool, arguments: c.arguments});
            assert.notEqual(result.isError, true, `${c.name}: ${JSON.stringify(result.content)}`);
            assert.deepEqual(JSON.parse(await readFile(join(dir, 'stdin'), 'utf8')), c.sent ?? c.arguments, c.name);
            const argv = (await readFile(join(dir, 'argv'), 'utf8')).trim().split('\n').slice(1);
            const want = c.context.map(v => v === '$project' ? project : v);
            assert.deepEqual(argv.slice(0, want.length), want, c.name);
        }
    } finally {
        await client.close();
        await mcp.instance.close();
        await rm(dir, {recursive: true, force: true});
    }
});

// Who made a nexus_secrets call, end to end (src/callers.ts): the real Claude executable the pinned SDK ships, started
// as the driver starts the admin AI's (no sandbox, the root rule's hook with the caller hook, main.ts), against a fake
// Messages API on 127.0.0.1 that scripts the model. The session calls nexus_secrets exec itself, then starts a
// sub-agent that calls it too. The helper is a stand-in that records the arguments the driver gives it: the session's
// call must reach it as caller=main and the sub-agent's as caller=child, the word on which the real helper runs or
// refuses exec (tools/secrets/mcp.go sessionItself; its unit tests, mcp_exec_test.go, check what each word does).
//
// So a change in what Claude stamps on a call (the PreToolUse hook's agent_id, or the tool use id in tools/call's
// _meta "claudecode/toolUseId") fails here: without agent_id the sub-agent would read as the session, and without the
// _meta id the session would read as a child. A functional test (a real process, a real socket):
// `npm run test:functional`, never in the unit tests. It needs the platform's Claude executable (npm ci with optional
// packages). It never uses a real token and never reads ~/.nexus.

import assert from 'node:assert/strict';
import { randomBytes } from 'node:crypto';
import { chmodSync, mkdirSync, mkdtempSync, readFileSync, rmSync, writeFileSync } from 'node:fs';
import { createServer, type IncomingMessage, type ServerResponse } from 'node:http';
import { type AddressInfo } from 'node:net';
import { tmpdir } from 'node:os';
import { join } from 'node:path';
import { after, test } from 'node:test';

import { query, type SDKMessage } from '@anthropic-ai/claude-agent-sdk';

import { accountsDir, configDirOf, type Account } from '../../src/account.js';
import { kCallerChild, kCallerMain, withCallerHooks } from '../../src/callers.js';
import { secretMcpServer } from '../../src/driver.js';
import { cacheEnv, harnessEnv, makeClaudeTmp } from '../../src/env.js';
import { rootHooks, spawnWithToken } from '../../src/wall.js';

const kSecrets = 'mcp__nexus__nexus_secrets';
const kExec = { action: 'exec', only: ['API_KEY'], command: ['deploy'] };
// The sub-agent's prompt: how the fake API tells the sub-agent's requests from the session's.
const kSubAgentPrompt = 'nexus-callers-sub-agent: call nexus_secrets exec once';

const roots: string[] = [];
after(() => {
    for (const r of roots) rmSync(r, { recursive: true, force: true });
});

interface Block { type: string; tool_use_id?: string; content?: unknown }

/** A Messages API that runs the script. The session: exec (toolu_main_0), then the sub-agent (toolu_main_1), then done.
 * The sub-agent: exec (toolu_sub_0), then done. Any other request (no tools) is answered with text. */
class FakeApi {
    readonly results = new Map<string, string>();
    readonly tools = new Set<string>();
    private readonly server = createServer((req, res) => { this.handle(req, res); });

    async listen(): Promise<number> {
        await new Promise<void>((done) => { this.server.listen(0, '127.0.0.1', done); });
        return (this.server.address() as AddressInfo).port;
    }

    close(): void {
        this.server.closeAllConnections();
        this.server.close();
    }

    private next(body: { tools?: { name: string }[]; messages: { role: string; content: unknown }[] }): unknown {
        if ((body.tools ?? []).length === 0) return undefined;
        for (const t of body.tools ?? []) this.tools.add(t.name);
        const first = JSON.stringify(body.messages[0]?.content ?? '');
        const sub = first.includes('nexus-callers-sub-agent');
        const answered: string[] = [];
        for (const m of body.messages) {
            if (!Array.isArray(m.content)) continue;
            for (const block of m.content as Block[]) {
                if (block.type === 'tool_result' && block.tool_use_id !== undefined) {
                    answered.push(block.tool_use_id);
                    this.results.set(block.tool_use_id, JSON.stringify(block.content ?? ''));
                }
            }
        }
        if (sub) {
            return answered.includes('toolu_sub_0') ? undefined : { type: 'tool_use', id: 'toolu_sub_0', name: kSecrets, input: kExec };
        }
        if (!answered.includes('toolu_main_0')) return { type: 'tool_use', id: 'toolu_main_0', name: kSecrets, input: kExec };
        if (!answered.includes('toolu_main_1')) {
            return { type: 'tool_use', id: 'toolu_main_1', name: 'Agent', input: { description: 'call exec', prompt: kSubAgentPrompt,
                subagent_type: 'general-purpose', run_in_background: false } };
        }
        return undefined;
    }

    private handle(req: IncomingMessage, res: ServerResponse): void {
        const chunks: Buffer[] = [];
        req.on('data', (c: Buffer) => chunks.push(c));
        req.on('end', () => {
            if (req.method !== 'POST' || !(req.url ?? '').startsWith('/v1/messages') || (req.url ?? '').includes('count_tokens')) {
                res.writeHead(req.url?.includes('count_tokens') ? 200 : 404, { 'content-type': 'application/json' });
                res.end(req.url?.includes('count_tokens') ? '{"input_tokens":1}' : '{}');
                return;
            }
            const body = JSON.parse(Buffer.concat(chunks).toString('utf8')) as {
                stream?: boolean; tools?: { name: string }[]; messages: { role: string; content: unknown }[];
            };
            const call = this.next(body) as { type: 'tool_use'; id: string; name: string; input: unknown } | undefined;
            const content = call === undefined ? [{ type: 'text', text: 'done' }] : [call];
            const stop = call === undefined ? 'end_turn' : 'tool_use';
            const id = `msg_${randomBytes(6).toString('hex')}`;
            if (body.stream !== true) {
                res.writeHead(200, { 'content-type': 'application/json' });
                res.end(JSON.stringify({ id, type: 'message', role: 'assistant', model: 'claude-fake', content, stop_reason: stop,
                    stop_sequence: null, usage: { input_tokens: 1, output_tokens: 1 } }));
                return;
            }
            res.writeHead(200, { 'content-type': 'text/event-stream', 'cache-control': 'no-cache' });
            const send = (event: string, data: unknown): void => { res.write(`event: ${event}\ndata: ${JSON.stringify(data)}\n\n`); };
            send('message_start', { type: 'message_start', message: { id, type: 'message', role: 'assistant', model: 'claude-fake',
                content: [], stop_reason: null, stop_sequence: null, usage: { input_tokens: 1, output_tokens: 1 } } });
            if (call !== undefined) {
                send('content_block_start', { type: 'content_block_start', index: 0, content_block: { ...call, input: {} } });
                send('content_block_delta', { type: 'content_block_delta', index: 0,
                    delta: { type: 'input_json_delta', partial_json: JSON.stringify(call.input) } });
            } else {
                send('content_block_start', { type: 'content_block_start', index: 0, content_block: { type: 'text', text: '' } });
                send('content_block_delta', { type: 'content_block_delta', index: 0, delta: { type: 'text_delta', text: 'done' } });
            }
            send('content_block_stop', { type: 'content_block_stop', index: 0 });
            send('message_delta', { type: 'message_delta', delta: { stop_reason: stop, stop_sequence: null }, usage: { output_tokens: 1 } });
            send('message_stop', { type: 'message_stop' });
            res.end();
        });
    }
}

void test("the admin AI's own exec reaches the helper as caller=main, its sub-agent's as caller=child", async () => {
    const runRoot = mkdtempSync(join(tmpdir(), 'nc-callers-'));
    roots.push(runRoot);
    const home = join(runRoot, 'h');
    const work = join(home, 'work');
    mkdirSync(work, { recursive: true });
    const dir = join(accountsDir(home), 'main');
    mkdirSync(dir, { recursive: true, mode: 0o700 });
    const account: Account = { name: 'main', dir, configDir: configDirOf(home, 'main'), token: `fake-${randomBytes(16).toString('hex')}` };
    // The stand-in helper: each call's arguments on a line of its own in calls, and its last argument as its answer.
    const calls = join(runRoot, 'calls');
    const helper = join(runRoot, 'nexus-secrets');
    writeFileSync(helper, `#!/bin/sh\ncat >/dev/null\necho "$*" >> '${calls}'\nfor a; do last=$a; done\nprintf '%s' "$last"\n`);
    chmodSync(helper, 0o700);
    const api = new FakeApi();
    const port = await api.listen();
    const closing: (() => void)[] = [() => { api.close(); }];
    try {
        const base: Record<string, string> = cacheEnv({
            PATH: process.env['PATH'] ?? '/usr/bin:/bin', HOME: home, LANG: 'C',
            ANTHROPIC_BASE_URL: `http://127.0.0.1:${port}`, DISABLE_TELEMETRY: '1', DISABLE_ERROR_REPORTING: '1',
            DISABLE_AUTOUPDATER: '1', CLAUDE_CODE_DISABLE_NONESSENTIAL_TRAFFIC: '1',
            CLAUDE_AGENT_SDK_CLIENT_APP: 'nexus-claude-driver-callers-test/0',
        }, join(runRoot, 't'));
        mkdirSync(base['TMPDIR'] ?? '', { recursive: true, mode: 0o700 });
        makeClaudeTmp(base['CLAUDE_CODE_TMPDIR'] ?? '');
        let stderr = '';
        const store = join(runRoot, 'server', 'vault', 'rowan', 'work');
        const q = query({
            prompt: 'callers',
            options: {
                cwd: work,
                env: harnessEnv(base, account),
                settingSources: [],
                permissionMode: 'bypassPermissions',
                allowDangerouslySkipPermissions: true,
                canUseTool: (_n, input) => Promise.resolve({ behavior: 'allow', updatedInput: input }),
                mcpServers: {
                    nexus: secretMcpServer((acct, what, why) => Promise.resolve(`asked ${acct} ${what}: ${why}`), undefined,
                        undefined, undefined, undefined, undefined, undefined, undefined, () => ({ helper, store, project: work })),
                },
                toolAliases: { nexus_secrets: kSecrets },
                maxTurns: 12,
                // As main.ts starts an AI with no sandbox (the admin mark): the root rule's hook with the caller hook.
                sandbox: { enabled: false },
                hooks: withCallerHooks(rootHooks(work, home)),
                spawnClaudeCodeProcess: spawnWithToken(account.token, (d) => { stderr += d; }),
            },
        });
        closing.push(() => { q.close(); });
        const said: SDKMessage[] = [];
        for await (const m of q as AsyncIterable<SDKMessage>) said.push(m);
        assert.ok(api.tools.has(kSecrets), `Claude did not expose ${kSecrets}: ${[...api.tools].join(' ')}; ${stderr.slice(-2000)}`);
        assert.ok(api.tools.has('Agent'), `Claude did not expose Agent: ${[...api.tools].join(' ')}`);
        const main = api.results.get('toolu_main_0');
        const sub = api.results.get('toolu_sub_0');
        assert.ok(main !== undefined, `the session's exec never answered; ${stderr.slice(-2000)}`);
        assert.ok(sub !== undefined, `the sub-agent's exec never answered; ${[...api.results.keys()].join(' ')}; ${stderr.slice(-2000)}`);
        assert.ok(main.includes(kCallerMain) && !main.includes(kCallerChild), `the session's exec: ${main}`);
        assert.ok(sub.includes(kCallerChild) && !sub.includes(kCallerMain), `the sub-agent's exec: ${sub}`);
        // Exactly the two calls reached the helper, each with the binding, the project and the caller word last.
        assert.deepEqual(readFileSync(calls, 'utf8').trim().split('\n').sort(),
            [`mcp-call ${store} ${work} ${kCallerChild}`, `mcp-call ${store} ${work} ${kCallerMain}`]);
    } finally {
        for (const c of closing) c();
    }
});

// The shared tool-link cases (tests/driver/tool_link_cases.json), answered by the Claude driver for Claude: Claude Code
// marks the nexus tools' server failed, the turn's start reads that status, reconnects the server or, when it stays
// failed, starts a new Claude process on the same conversation, and the line the AI is given with that turn's prompt
// must be the case's. drivers/rpc/test_tool_link_cases.py answers the same cases for Codex, Grok, Antigravity and Muse.
// The harness is a fake: no real time, no process, no network.

import assert from 'node:assert/strict';
import {readFileSync} from 'node:fs';
import {test} from 'node:test';

import type {McpServerStatus} from '@anthropic-ai/claude-agent-sdk';

import {kNexusServer, toolLinkNote, type ToolLinkOutcome} from '../../src/tool-link.js';
import type {FakeHarness} from '../fake-harness.js';
import {result} from '../fake-harness.js';
import {line, settle, started} from './host.js';

interface Case {name: string; harness: string; outcome: ToolLinkOutcome; cause: string; line: string}

// From dist/test/unit to the repository's root.
const kCorpus = JSON.parse(readFileSync(new URL('../../../../../tests/driver/tool_link_cases.json', import.meta.url), 'utf8')) as {ways: Record<string, string[]>; cases: Case[]};
const kError = 'Connection closed';

/** A harness whose nexus server Claude marks `status`, and reconnects as `reconnect` says. */
function tools(h: FakeHarness, status: () => McpServerStatus['status'], reconnect?: () => Promise<void>): string[] {
    const asked: string[] = [];
    Object.assign(h, {
        mcpServerStatus: () => {
            asked.push('status');
            const s = status();
            return Promise.resolve([{name: kNexusServer, status: s, ...(s === 'failed' ? {error: kError} : {})}]);
        },
        ...(reconnect === undefined ? {} : {reconnectMcpServer: (name: string) => { asked.push(`reconnect ${name}`); return reconnect(); }}),
    });
    return asked;
}

void test('the line is the same words for every harness', () => {
    for (const c of kCorpus.cases) assert.equal(toolLinkNote(c.outcome, c.cause), c.line, c.name);
});

void test('every way Claude has is a case', () => {
    const mine = kCorpus.cases.filter((c) => c.harness === 'claude').map((c) => c.outcome);
    assert.deepEqual([...new Set(mine)].sort(), [...(kCorpus.ways['claude'] ?? [])].sort());
});

void test('the driver answers every Claude case at the turn\'s start', async () => {
    const mine = kCorpus.cases.filter((c) => c.harness === 'claude');
    assert.ok(mine.length > 0, 'no claude case in tests/driver/tool_link_cases.json');
    for (const c of mine) {
        let first: string[] = [];
        let up = false;
        let processes = 0;
        const {host, driver} = await started({}, (h) => {
            if (processes++ === 0) {
                // The first process: its nexus server failed; a reconnect brings it back only in the 'reconnected' case.
                first = tools(h, () => (up ? 'connected' : 'failed'), () => {
                    if (c.outcome === 'reconnected') { up = true; return Promise.resolve(); }
                    return Promise.reject(new Error('Server not found'));
                });
            } else {
                tools(h, () => 'connected');
            }
        });
        host.untraced = 'The model does not carry the tools\' status.';
        driver.feed(line({kind: 'send', turn: 1, prompt: 'Build it'}));
        await settle();
        assert.deepEqual(first.slice(0, 2), ['status', 'reconnect nexus'], c.name);
        assert.equal(host.harnesses.length, c.outcome === 'reconnected' ? 1 : 2, c.name);
        if (c.outcome === 'new-host') {
            assert.ok(host.harnesses[0]?.calls.includes('close'), c.name);
            assert.equal(host.harness.start.resume, host.harnesses[0]?.start.sessionId ?? host.harnesses[0]?.start.resume, c.name);
        }
        assert.deepEqual(host.harness.prompts, [`${c.line}\n\nBuild it`], c.name);
        assert.ok(host.logs.some((l) => l.includes(c.cause)), `${c.name}: the drop is said in the server's log`);
        // Said once: the next turn's prompt is the person's alone.
        host.harness.emit(result(host.harness.start.sessionId ?? host.harness.start.resume ?? 'session-1'));
        await settle();
        driver.feed(line({kind: 'send', turn: 2, prompt: 'And test it'}));
        await settle();
        assert.equal(host.harness.prompts.at(-1), 'And test it', c.name);
    }
});

void test('tools that are up leave the prompt as it is and log nothing', async () => {
    let asked: string[] = [];
    const {host, driver} = await started({}, (h) => { asked = tools(h, () => 'connected', () => Promise.reject(new Error('not asked'))); });
    host.untraced = 'The model does not carry the tools\' status.';
    driver.feed(line({kind: 'send', turn: 1, prompt: 'Build it'}));
    await settle();
    assert.deepEqual(asked, ['status']);
    assert.deepEqual(host.harness.prompts, ['Build it']);
    assert.equal(host.harnesses.length, 1);
    assert.ok(!host.logs.some((l) => l.includes('nexus tools')));
});

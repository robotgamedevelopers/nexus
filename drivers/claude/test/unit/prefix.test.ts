// The fixed prefix the Claude driver's AI starts with, in tokens (roadmap t-fh-prefix): what the driver adds to the
// startup context (the setup guide, the file-access rule, the bus lines) and every tool its MCP server lists with
// every binding on (name, description, input schema). A token is estimated as a fourth of a UTF-8 byte, rounded up: a
// local approximation, deterministic, not a vendor's tokenizer; drivers/rpc/prefix_table.py counts the same way for
// Codex, Grok, Antigravity and Muse, and prints the launcher's text (the nova tool table, the same for every harness)
// that this table leaves out, with the project's AGENTS.md, counted apart. Claude Code's own system prompt and built-in
// tools are Anthropic's and not counted. No network: the tools are listed over an in-memory transport.

import assert from 'node:assert/strict';
import { readFileSync } from 'node:fs';
import { test } from 'node:test';

import { busHookLine, childChoiceLine, kPeerLine } from '../../src/startup-text.js';
import { listedTools } from '../../src/tool-check.js';

/** The approximate tokens of `text`: ceil(UTF-8 bytes / 4). */
const tokens = (text: string): number => Math.ceil(Buffer.byteLength(text, 'utf8') / 4);

const read = (name: string): string => readFileSync(new URL(`../../src/${name}`, import.meta.url), 'utf8').trim();

// Budgets: the measured numbers (2026-12-04, after the trim) plus about 3 percent of slack. Lower them when the prefix
// is cut; raise them only with the reason in the change. 2026-12-05: tools 7480 to 7680 for nexus_ui, a new tool
// (configuration by talking with your AI, docs/ui-configuration.md), its description trimmed to about 190 tokens.
// 2026-12-06: tools 7680 to 8040 for nexus_bsky (roadmap t-v1-bsky-min), +nexus_mail (t-v1-mail-min),
// +nexus_discord (t-v1-discord-min); measured 8184 tokens with all 3 enabled plus ~3 percent slack.
// The budget includes the secret-setting guidance and excludes the retired session-opening tool.
// 2026-12-15: tools 8500 to 8560 for nexus_ssh action login (a deploy login routed for the AI, docs/policy.md
// "Deploy logins"), its words trimmed first; measured 8547.
// 2026-12-18: tools 8560 to 8600 for nexus_bus_status restart and its stalled state and notify kind (rough edge
// re-f0f12c10: an admin AI restarting a wedged AI), the start sentence merged with it to share words; measured 8581.
// 2026-12-18: startup 420 to 490 for the child-choice line (owner, 2026-12-18: children on any model, at any effort,
// medium by default; drivers/rpc/nexus_rpc/child-choice.txt and startup-text.ts kClaudeChildLine); measured 477.
// 2026-12-19: tools 8600 to 8640 for nexus_fleet's secrets (rough edge re-eaa90967: a play that needs a secret could
// not be run inside nexus), one short line; about 33 tokens over the 8581 measured.
const kBudget = { startup: 490, tools: 8640 };

void test('the estimate is a fourth of the bytes, rounded up', () => {
    assert.deepEqual(['', 'a', 'abcd', 'abcde', 'é'].map(tokens), [0, 1, 1, 2, 1]);
});

void test('the Claude prefix stays inside its budget', async () => {
    const parts = {
        'driver: AI setup guide': read('ai-setup.txt'),
        'driver: file access rule': read('file-access-rule.txt'),
        'driver: bus hook': busHookLine('/d/bin/nova-bus', 'ai'),
        'driver: peer messages': kPeerLine,
        'driver: child choice': childChoiceLine(read('child-choice.txt')),
    };
    const startup = Object.values(parts).reduce((n, text) => n + tokens(text), 0);
    const listed = (await listedTools()).filter((t) => t.listing === 'every-binding');
    assert.ok(listed.every((t) => t.name !== 'nexus_session_open'));
    assert.ok(listed.length > 10, 'the every-binding listing is missing');
    const tools = listed.reduce((n, t) => n + tokens(JSON.stringify({ name: t.name, description: t.description ?? '', inputSchema: t.inputSchema })), 0);
    console.log(`fixed prefix, Claude, approximate tokens (ceil(UTF-8 bytes / 4)), every binding on: startup ${String(startup)} tools ${String(tools)} total ${String(startup + tools)}`);
    console.log('startup parts: ' + Object.entries(parts).map(([name, text]) => `${name} ${String(tokens(text))}`).join(', '));
    assert.ok(startup <= kBudget.startup, `the startup prefix is ${String(startup)} tokens, past ${String(kBudget.startup)}`);
    assert.ok(tools <= kBudget.tools, `the tool prefix is ${String(tools)} tokens, past ${String(kBudget.tools)}`);
});

// The size guard on every nexus_* tool's result (src/result-cap.ts): a result that fits is unchanged; one past the cap
// is cut on a character boundary and ends with the notice that names the full size and how to get the rest.

import assert from 'node:assert/strict';
import { test } from 'node:test';
import { tool } from '@anthropic-ai/claude-agent-sdk';
import { z } from 'zod';

import { capResult, capped, kGeneralHint, kNarrowingHints, kToolResultCap, truncationNotice, utf8Prefix } from '../../src/result-cap.js';

const text = (t: string) => ({ content: [{ type: 'text' as const, text: t }] });
const bytes = (t: string) => Buffer.byteLength(t, 'utf8');

void test('the cap is 64 KiB, the same as the RPC drivers\' (result_cap.py)', () => {
    assert.equal(kToolResultCap, 65536);
});

void test('a result under or at the cap is returned unchanged', () => {
    for (const t of ['', 'ok', 'x'.repeat(kToolResultCap)]) {
        const result = { isError: false, ...text(t) };
        assert.equal(capResult('nexus_sprint', result), result);
    }
});

void test('a result over the cap is cut to the cap with the exact notice and the full size', () => {
    const full = 'a'.repeat(1024 * 1024);
    const out = capResult('nexus_sprint', { isError: false, ...text(full) });
    const got = out.content[0]?.type === 'text' ? out.content[0].text : '';
    const notice = truncationNotice('nexus_sprint', 1024 * 1024);
    assert.equal(notice, '\n\n[Result truncated: the full result is 1048576 bytes; only its start is shown, 64 KiB with '
        + 'this note. Name one record: action show with args [<name>]; for the queue, action queue with args ["--state", '
        + '<state>] or ["--json"] (nova-sprint help show, help queue).]');
    assert.equal(bytes(got), kToolResultCap);
    assert.equal(got, 'a'.repeat(kToolResultCap - bytes(notice)) + notice);
    assert.equal(out.isError, false);
});

void test('each tool gets its own narrowing hint, and any other the general one', () => {
    assert.ok(truncationNotice('nexus_registry', 9).endsWith(` ${kNarrowingHints['nexus_registry'] ?? '-'}]`));
    assert.ok(truncationNotice('nexus_fleet', 9).endsWith(` ${kGeneralHint}]`));
});

void test('multibyte text is cut between characters, never inside one', () => {
    for (const ch of ['é', '€', '😀']) {          // two, three and four bytes
        for (let shift = 0; shift < 4; shift++) {
            const full = 'x'.repeat(shift) + ch.repeat(kToolResultCap);
            const out = capResult('nexus_cairn', text(full));
            const got = out.content[0]?.type === 'text' ? out.content[0].text : '';
            assert.ok(bytes(got) <= kToolResultCap, `${ch} ${shift}`);
            assert.ok(!got.includes('�'), `${ch} ${shift}: a character was split`);
            assert.ok(got.endsWith(truncationNotice('nexus_cairn', bytes(full))));
        }
    }
    assert.equal(utf8Prefix('a€b', 2), 'a');
    assert.equal(utf8Prefix('a€b', 4), 'a€');
    assert.equal(utf8Prefix('a€b', 0), '');
});

void test('several text parts share the cap, the notice ends the one cut, and other parts are kept', () => {
    const image = { type: 'image' as const, data: 'AAAA', mimeType: 'image/png' };
    const half = 'b'.repeat(40000);
    const out = capResult('nexus_tools', { content: [{ type: 'text', text: half }, image, { type: 'text', text: half }, { type: 'text', text: 'tail' }] });
    assert.equal(out.content.length, 3);
    assert.deepEqual(out.content[1], image);
    const texts = out.content.flatMap((c) => c.type === 'text' ? [c.text] : []);
    assert.equal(texts[0], half);
    assert.equal(texts.reduce((n, t) => n + bytes(t), 0), kToolResultCap);
    assert.ok(texts[1]?.endsWith(truncationNotice('nexus_tools', 80004)));
});

void test('a tool wrapped by capped answers through the cap', async () => {
    const big = tool('nexus_registry', 'd', { n: z.number() }, async ({ n }) => Promise.resolve(text('r'.repeat(n))));
    const small = await capped(big).handler({ n: 10 }, undefined);
    assert.deepEqual(small, text('r'.repeat(10)));
    const cut = await capped(big).handler({ n: 200000 }, undefined);
    const got = cut.content[0]?.type === 'text' ? cut.content[0].text : '';
    assert.equal(bytes(got), kToolResultCap);
    assert.ok(got.endsWith(truncationNotice('nexus_registry', 200000)));
});

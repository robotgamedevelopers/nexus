// How every nexus_* tool's answer is given (src/result-cap.ts; docs/policy.md, "A tool answer too large for one turn"):
// an answer that fits is unchanged; a larger one is its head, the path of a file in the AI's work dir holding the whole,
// and how to read it; the driver keeps its newest files only; a file that cannot be written is said, never silent.
// Files only inside this test's own temporary tree under its working directory: no clock, no sockets, no network.

import assert from 'node:assert/strict';
import { chmodSync, mkdtempSync, readdirSync, readFileSync, rmSync, rmdirSync, statSync, unlinkSync } from 'node:fs';
import { join } from 'node:path';
import { after, test } from 'node:test';
import { tool } from '@anthropic-ai/claude-agent-sdk';
import { z } from 'zod';

import {
    capResult, capped, kDefaultLimits, kGeneralHint, kNarrowingHints, kSpillPrefix, kToolResultCap, limitsFrom, Spill,
    spilledNotice, truncationNotice, utf8Prefix,
} from '../../src/result-cap.js';

const text = (t: string) => ({ content: [{ type: 'text' as const, text: t }] });
const bytes = (t: string) => Buffer.byteLength(t, 'utf8');
const first = (r: { content: { type: string; text?: string }[] }) => r.content[0]?.text ?? '';

const trees: string[] = [];
after(() => { for (const t of trees) { chmodSync(t, 0o700); rmSync(t, { recursive: true, force: true }); } });
function work(): string {
    const dir = mkdtempSync(join(process.cwd(), '.result-cap-test-'));
    trees.push(dir);
    return dir;
}
function spillIn(dir: string, limits: Partial<typeof kDefaultLimits> = {}, said: string[] = []): Spill {
    let n = 0;
    return new Spill(dir, { ...kDefaultLimits, ...limits }, () => `t${n++}`, (line) => said.push(line));
}

void test('the defaults are the server\'s, and the same as the RPC drivers\' (result_cap.py)', () => {
    assert.equal(kToolResultCap, 65536);
    assert.deepEqual(kDefaultLimits, { answer: 65536, head: 8192, file: 67108864, keep: 32 });
    assert.deepEqual(limitsFrom(undefined), kDefaultLimits);
    assert.deepEqual(limitsFrom('answer=4096,head=512,file=65536,keep=2'), { answer: 4096, head: 512, file: 65536, keep: 2 });
});

void test('a limits line that cannot be read is said and the defaults used', () => {
    for (const bad of ['answer=x', 'nope=1', 'answer=100,head=200', 'keep=0', 'answer']) {
        const said: string[] = [];
        assert.deepEqual(limitsFrom(bad, (l) => said.push(l)), kDefaultLimits, bad);
        assert.equal(said.length, 1, bad);
        assert.ok(said[0]?.includes('NEXUS_TOOL_ANSWER'), bad);
    }
});

void test('an answer under or at the limit is returned unchanged and nothing is written', () => {
    const dir = work();
    const spill = spillIn(dir);
    for (const t of ['', 'ok', 'x'.repeat(kToolResultCap)]) {
        const result = { isError: false, ...text(t) };
        assert.equal(capResult('nexus_sprint', result, spill), result);
    }
    assert.deepEqual(readdirSync(dir), []);
});

void test('a large answer is its head and the path of the whole, in the work dir', () => {
    const dir = work();
    const full = Array.from({ length: 200000 }, (_, i) => `line ${i}\n`).join('');
    const out = capResult('nexus_sprint', { isError: false, ...text(full) }, spillIn(dir));
    const path = join(dir, `${kSpillPrefix}t0`, '1-nexus_sprint.txt');
    assert.equal(readFileSync(path, 'utf8'), full, 'the file holds the whole answer');
    const notice = spilledNotice('nexus_sprint', bytes(full), 8192, path, kDefaultLimits.file);
    assert.equal(notice, `\n\n[Output too large for one answer: ${bytes(full)} bytes, of which the first 8192 are above. `
        + `The whole output is in ${path}. Read it with your file-reading tool, or in your shell with sed -n '1,200p' `
        + `'${path}' or grep. ${kNarrowingHints['nexus_sprint'] ?? '-'}]`);
    assert.equal(first(out), full.slice(0, 8192) + notice);
    assert.equal(out.isError, false);
    assert.equal(statSync(path).mode & 0o777, 0o600);
    assert.equal(statSync(join(dir, `${kSpillPrefix}t0`)).mode & 0o777, 0o700);
    assert.equal(readFileSync(join(dir, `${kSpillPrefix}t0`, '.gitignore'), 'utf8'), '*\n');
});

void test('the file holds at most its limit, and says so', () => {
    const dir = work();
    const out = capResult('nexus_cairn', text('z'.repeat(300000)), spillIn(dir, { file: 100000 }));
    const path = join(dir, `${kSpillPrefix}t0`, '1-nexus_cairn.txt');
    assert.equal(readFileSync(path, 'utf8'), 'z'.repeat(100000));
    assert.ok(first(out).includes(`The whole output is in ${path} (its first 100000 bytes: the file holds no more).`));
});

void test('the driver keeps its newest files only', () => {
    const dir = work();
    const spill = spillIn(dir, { keep: 2 });
    for (let i = 0; i < 4; i++) capResult('nexus_fleet', text('q'.repeat(kToolResultCap + 1)), spill);
    assert.deepEqual(readdirSync(join(dir, `${kSpillPrefix}t0`)).sort(), ['.gitignore', '3-nexus_fleet.txt', '4-nexus_fleet.txt']);
});

void test('a folder housekeeping took is made again', () => {
    const dir = work();
    const spill = spillIn(dir);
    capResult('nexus_fleet', text('q'.repeat(kToolResultCap + 1)), spill);
    const gone = join(dir, `${kSpillPrefix}t0`);
    for (const f of readdirSync(gone)) unlinkSync(join(gone, f));
    rmdirSync(gone);
    const out = capResult('nexus_fleet', text('r'.repeat(kToolResultCap + 1)), spill);
    const path = join(dir, `${kSpillPrefix}t1`, '2-nexus_fleet.txt');
    assert.equal(readFileSync(path, 'utf8'), 'r'.repeat(kToolResultCap + 1));
    assert.ok(first(out).includes(path));
});

void test('a file that cannot be written is said, and the answer cut at the limit as before', () => {
    const dir = work();
    const full = 'a'.repeat(1024 * 1024);
    chmodSync(dir, 0o500);
    let out;
    try {
        out = capResult('nexus_sprint', { isError: false, ...text(full) }, spillIn(dir));
    } finally {
        chmodSync(dir, 0o700);
    }
    assert.equal(bytes(first(out)), kToolResultCap);
    assert.ok(first(out).includes('The whole output could not be kept in a file for you: EACCES'), first(out).slice(-300));
    const none = first(capResult('nexus_sprint', text(full)));
    const notice = truncationNotice('nexus_sprint', bytes(full), 'this driver has no work dir to keep it in');
    assert.equal(none, 'a'.repeat(kToolResultCap - bytes(notice)) + notice);
    assert.ok(first(capResult('nexus_sprint', text(full), new Spill(''))).includes('no work dir'));
});

void test('each tool gets its own narrowing hint, and any other the general one', () => {
    assert.ok(truncationNotice('nexus_registry', 9, 'w').endsWith(` ${kNarrowingHints['nexus_registry'] ?? '-'}]`));
    assert.ok(spilledNotice('nexus_fleet', 9, 1, '/p', 5).endsWith(` ${kGeneralHint}]`));
});

void test('multibyte text is cut between characters, never inside one, and kept whole in the file', () => {
    const dir = work();
    const spill = spillIn(dir);
    for (const ch of ['é', '€', '😀']) {          // two, three and four bytes
        for (let shift = 0; shift < 4; shift++) {
            const full = 'x'.repeat(shift) + ch.repeat(kToolResultCap);
            const got = first(capResult('nexus_cairn', text(full), spill));
            assert.ok(bytes(got) <= kToolResultCap, `${ch} ${shift}`);
            assert.ok(!got.includes('�'), `${ch} ${shift}: a character was split`);
            assert.equal(readFileSync(spill.files[spill.files.length - 1] ?? '', 'utf8'), full);
        }
    }
    assert.equal(utf8Prefix('a€b', 2), 'a');
    assert.equal(utf8Prefix('a€b', 4), 'a€');
    assert.equal(utf8Prefix('a€b', 0), '');
});

void test('text parts share the head, the file holds them all, and other parts are kept', () => {
    const dir = work();
    const spill = spillIn(dir);
    const image = { type: 'image' as const, data: 'AAAA', mimeType: 'image/png' };
    const half = 'b'.repeat(40000);
    const out = capResult('nexus_tools', { content: [{ type: 'text', text: half }, image, { type: 'text', text: half }, { type: 'text', text: 'tail' }] }, spill);
    assert.equal(out.content.length, 2);
    assert.deepEqual(out.content[1], image);
    assert.ok(first(out).startsWith(`${'b'.repeat(8192)}\n\n[Output too large`));
    assert.equal(readFileSync(spill.files[0] ?? '', 'utf8'), `${half}\n${half}\ntail`);
});

void test('a tool wrapped by capped answers through the spill', async () => {
    const dir = work();
    const spill = spillIn(dir);
    const big = tool('nexus_registry', 'd', { n: z.number() }, async ({ n }) => Promise.resolve(text('r'.repeat(n))));
    assert.deepEqual(await capped(big, () => spill).handler({ n: 10 }, undefined), text('r'.repeat(10)));
    const cut = await capped(big, () => spill).handler({ n: 200000 }, undefined);
    assert.ok(first(cut).startsWith(`${'r'.repeat(8192)}\n\n[Output too large for one answer: 200000 bytes`));
    assert.equal(readFileSync(join(dir, `${kSpillPrefix}t0`, '1-nexus_registry.txt'), 'utf8'), 'r'.repeat(200000));
});

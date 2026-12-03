// The driver's compaction lines (docs/driver-protocol.md, "Compaction"; docs/compaction.md): Claude Code's compaction
// of the AI's context, as one start and one end for the server's one green bubble. The messages are the SDK's own
// types (SDKStatusMessage, SDKCompactBoundaryMessage, @anthropic-ai/claude-agent-sdk 0.3.322) in the order Claude Code
// 2.1.322's code writes them (its sdk_status "compacting", again every 30 s while it runs, then null with
// compact_result); no recording of a live compaction exists yet. No process, clock or network here.

import assert from 'node:assert/strict';
import { test } from 'node:test';

import type { SDKMessage } from '@anthropic-ai/claude-agent-sdk';

import type { DriverMessage } from '../../src/protocol.js';
import { result } from '../fake-harness.js';
import { line, settle, started } from './host.js';

const S = 'session-1';
const base = { type: 'system', uuid: '00000000-0000-0000-0000-000000000000', session_id: S } as const;

const compacting = { ...base, subtype: 'status', status: 'compacting' } as SDKMessage;
const requesting = { ...base, subtype: 'status', status: 'requesting' } as SDKMessage;
const success = { ...base, subtype: 'status', status: null, compact_result: 'success' } as SDKMessage;
const failed = { ...base, subtype: 'status', status: null, compact_result: 'failed', compact_error: 'aborted' } as SDKMessage;
const plainNull = { ...base, subtype: 'status', status: null } as SDKMessage;
const boundary = { ...base, subtype: 'compact_boundary', compact_metadata: { trigger: 'auto', pre_tokens: 180000 } } as SDKMessage;

/** The compaction lines, in order, and the turns' ends among them. */
function compactions(out: DriverMessage[]): string[] {
    return out.flatMap((m) => m.kind === 'compaction' ? [m.phase === 'start' ? 'start' : `end ${String(m.ok)}`]
        : m.kind === 'done' ? [`done ${String(m.turn)}`] : []);
}

void test('compaction: a compaction inside a turn is one start and one end, ok', async () => {
    const { host, driver } = await started();
    driver.feed(line({ kind: 'send', turn: 1, prompt: 'Keep going.' }));
    await settle();
    // Claude Code says "compacting" again every 30 s while a long compaction runs: still one start.
    host.harness.emit(compacting, requesting, compacting, boundary, success, result(S));
    await settle();
    assert.deepEqual(compactions(host.take()), ['start', 'end true', 'done 1']);
});

void test('compaction: a failed compaction ends not ok, so the server logs it and shows nothing', async () => {
    const { host, driver } = await started();
    driver.feed(line({ kind: 'send', turn: 1, prompt: 'Keep going.' }));
    await settle();
    host.harness.emit(compacting, failed, result(S));
    await settle();
    assert.deepEqual(compactions(host.take()), ['start', 'end false', 'done 1']);
});

void test('compaction: an end with no result is compacted only when its boundary came', async () => {
    const { host, driver } = await started();
    driver.feed(line({ kind: 'send', turn: 1, prompt: 'a' }));
    await settle();
    host.harness.emit(compacting, boundary, plainNull, compacting, plainNull, result(S));
    await settle();
    assert.deepEqual(compactions(host.take()), ['start', 'end true', 'start', 'end false', 'done 1']);
});

void test('compaction: with no turn open (Claude Code compacts an idle conversation) it is still reported', async () => {
    const { host, driver } = await started();
    driver.feed(line({ kind: 'send', turn: 1, prompt: 'a' }));
    await settle();
    host.harness.emit(result(S));
    await settle();
    host.take();
    host.harness.emit(compacting, boundary, success);
    await settle();
    assert.deepEqual(compactions(host.take()), ['start', 'end true']);
});

void test('compaction: a boundary or a status outside a compaction writes nothing', async () => {
    const { host, driver } = await started();
    driver.feed(line({ kind: 'send', turn: 1, prompt: 'a' }));
    await settle();
    host.harness.emit(boundary, requesting, success, plainNull, result(S));
    await settle();
    assert.deepEqual(compactions(host.take()), ['done 1']);
});

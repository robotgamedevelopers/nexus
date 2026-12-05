// The notes on the Claude driver's tools (docs/notes.md): nexus_bus_send's `at`, `in`, `key` and `every`, and nexus_bus_status's
// scheduled, cancel and board verbs, as the driver checks them and hands them to the server. No server, no time.
import assert from 'node:assert/strict';
import { test } from 'node:test';
import { nativeBusStatus, nativeBusTool, type NativeSend, type PeerMessage } from '../../src/bus-sender.js';
import type { BusQueryArgs } from '../../src/protocol.js';

type Schema = Record<string, {safeParse(v: unknown): {success: boolean}} | undefined>;

void test('nexus_bus_send takes at or in, not both, and hands either to the server', async () => {
    const sent: PeerMessage[] = [];
    const send: NativeSend = args => { sent.push(args); return Promise.resolve({receipt: 'Scheduled nw-1', error: ''}); };
    const tool = nativeBusTool(send);
    const schema = tool.inputSchema as unknown as Schema;
    for (const at of ['2026-12-02T16:45Z', '2026-12-02T16:45:30Z', '2026-12-02 16:45Z'])
        assert.ok(schema['at']?.safeParse(at).success, at);
    for (const at of ['2026-12-02T16:45', '2026-12-02T16:45+01:00', 'tomorrow'])
        assert.ok(!schema['at']?.safeParse(at).success, at);
    for (const d of ['40m', '2h', '1h30m', '3d', '90s']) assert.ok(schema['in']?.safeParse(d).success, d);
    for (const d of ['40', 'm', '1 h', '-5m', '2w']) assert.ok(!schema['in']?.safeParse(d).success, d);
    const both = await tool.handler({to: 'ada', subject: 's', body: 'b', at: '2026-12-02T16:45Z', in: '40m'}, {});
    assert.ok(both.isError);
    assert.deepEqual(sent, []);
    const wake = {to: 'ada', subject: 'Check the profile', body: 'It ends at 16:40.', in: '40m'};
    const answer = await tool.handler(wake, {});
    assert.ok(!answer.isError);
    assert.deepEqual(sent, [wake]);
    // A key (a slug) goes with at or in, to the server, which replaces a pending wake of the same key.
    for (const k of ['ci-watch', 'a', 'run2']) assert.ok(schema['key']?.safeParse(k).success, k);
    for (const k of ['CI', '-x', 'a b', 'a'.repeat(65)]) assert.ok(!schema['key']?.safeParse(k).success, k);
    sent.length = 0;
    const keyed = {...wake, key: 'ci-watch'};
    assert.ok(!(await tool.handler(keyed, {})).isError);
    assert.ok((await tool.handler({to: 'ada', subject: 's', body: 'b', key: 'ci-watch'}, {})).isError);
    assert.deepEqual(sent, [keyed]);
    // A timer: every (a duration, in the grammar of in) with a key repeats; without a key it is refused here, and every
    // alone counts as timed, so a key with it is taken. The server checks the range (5m to 30d).
    for (const d of ['5m', '1d', '7d', '1h30m']) assert.ok(schema['every']?.safeParse(d).success, d);
    for (const d of ['daily', '1 d', '2w', '30']) assert.ok(!schema['every']?.safeParse(d).success, d);
    sent.length = 0;
    const daily = {to: 'ada', subject: 'Standup', body: 'Read the night\'s CI.', at: '2026-12-05T08:00Z', every: '1d', key: 'standup'};
    assert.ok(!(await tool.handler(daily, {})).isError);
    const repeating = {to: 'ada', subject: 'Queue', body: 'Look.', every: '30m', key: 'queue'};
    assert.ok(!(await tool.handler(repeating, {})).isError);
    const keyless = await tool.handler({to: 'ada', subject: 's', body: 'b', every: '1d'}, {});
    assert.ok(keyless.isError);
    assert.match(JSON.stringify(keyless.content), /needs a key/u);
    assert.ok((await tool.handler({to: 'ada', subject: 's', body: 'b', every: '1d', key: 'k', at: '2026-12-05T08:00Z', in: '1h'}, {})).isError);
    assert.deepEqual(sent, [daily, repeating]);
    sent.length = 0;
    // On a server without native messaging a timed message is refused, never sent now on the old bus.
    let legacyUsed = false;
    const legacy = {handler: () => { legacyUsed = true; return Promise.resolve({content: []}); }} as never;
    const old = await nativeBusTool(send, legacy, () => false).handler(wake, {});
    assert.ok(old.isError);
    assert.ok((await nativeBusTool(send, legacy, () => false).handler(repeating, {})).isError);
    assert.equal(legacyUsed, false);
    assert.deepEqual(sent, []);
});

void test('nexus_bus_status hands the notes verbs to the server with their arguments, and checks them first', async () => {
    const asked: BusQueryArgs[] = [];
    const status = nativeBusStatus(q => { asked.push(q); return Promise.resolve({receipt: 'ok', error: ''}); });
    const call = async (args: Record<string, unknown>) => status.handler(args, {});
    assert.ok(!(await call({action: 'scheduled'})).isError);
    assert.ok(!(await call({action: 'cancel', id: 'nw-4'})).isError);
    assert.ok(!(await call({action: 'board'})).isError);
    assert.ok(!(await call({action: 'board all'})).isError);
    const post = {action: 'board post', text: 'Who takes the build?', attach: ['out/log.txt']};
    assert.ok(!(await call(post)).isError);
    assert.ok(!(await call({action: 'board post', to: 'nexus/emma', text: 'for you'})).isError);
    assert.ok(!(await call({action: 'board take', id: 'nb-7'})).isError);
    assert.ok(!(await call({action: 'board save', id: 'nb-7', name: 'log.txt'})).isError);
    assert.deepEqual(asked, [{action: 'scheduled'}, {action: 'cancel', id: 'nw-4'}, {action: 'board'},
        {action: 'board all'}, post,
        {action: 'board post', to: 'nexus/emma', text: 'for you'}, {action: 'board take', id: 'nb-7'},
        {action: 'board save', id: 'nb-7', name: 'log.txt'}]);
    asked.length = 0;
    // A store's ids carry its epoch (16 hex digits); a wrong-length one is refused.
    assert.ok(!(await call({action: 'board take', id: 'nb-0123456789abcdef-12'})).isError);
    assert.ok((await call({action: 'board take', id: 'nb-0123456789abcde-12'})).isError);
    assert.deepEqual(asked, [{action: 'board take', id: 'nb-0123456789abcdef-12'}]);
    asked.length = 0;
    // Each refused before the server is asked.
    for (const bad of [{action: 'cancel'}, {action: 'cancel', id: 'nb-x'}, {action: 'board post'},
        {action: 'board', text: 'x'}, {action: 'board read', id: 'nb-1', to: 'emma'}, {action: 'board take', id: 'nb-1', name: 'a'},
        {action: 'scheduled', id: 'nw-1'}, {action: 'cancel', id: 'nx-3-' + 'a'.repeat(32)}])
        assert.ok((await call(bad)).isError, JSON.stringify(bad));
    assert.deepEqual(asked, []);
    // delivery is still asked as "delivery <id>".
    await call({action: 'delivery', id: 'nx-3-' + 'a'.repeat(32)});
    assert.deepEqual(asked, [{action: 'delivery nx-3-' + 'a'.repeat(32)}]);
});

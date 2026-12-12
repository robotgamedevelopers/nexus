// The house tools in the Claude driver (docs/house.md): which are offered, the `house` line each writes and its
// answer, and the refusals made before anything is sent. The shared nexus_source cases are tool-cases.test.ts's. No
// clock, no network: the driver runs on a TestHost and its MCP server over an in-memory transport.

import assert from 'node:assert/strict';
import {mkdtemp, rm, symlink, unlink, writeFile, mkdir} from 'node:fs/promises';
import {tmpdir} from 'node:os';
import {join} from 'node:path';
import {test} from 'node:test';

import {Client} from '@modelcontextprotocol/sdk/client/index.js';
import {InMemoryTransport} from '@modelcontextprotocol/sdk/inMemory.js';
import {ToolListChangedNotificationSchema} from '@modelcontextprotocol/sdk/types.js';

import {secretMcpServer, type HarnessStart} from '../../src/driver.js';
import {houseFields, kDiscordCrossAiRefusal, sourceCall, type HouseBinding} from '../../src/house.js';
import {decodeServerLine, type DriverMessage} from '../../src/protocol.js';
import {line, settle, started, type TestHost} from './host.js';
import {makeSource} from './source-fixture.js';
import {result} from '../fake-harness.js';

const kNames = ['nexus_source', 'nexus_rough_edge', 'nexus_asked', 'nexus_ui', 'nexus_version', 'nexus_discord'];
const kServer = {kind: 'server', features: ['native-bus', 'house', 'ui', 'version', 'discord'], source: '/b/source', build: '3f2a1b9c', version: '0.2.17'};

function house(start: HarnessStart): HouseBinding {
    assert.ok(start.house);
    return start.house;
}

async function connected(start: HarnessStart) {
    const mcp = secretMcpServer(start.askSecret, undefined, undefined, undefined, undefined, undefined, undefined,
        undefined, undefined, undefined, undefined, undefined, undefined, undefined, undefined, house(start));
    const client = new Client({name: 'house-test', version: '1'});
    let changed = 0;
    client.setNotificationHandler(ToolListChangedNotificationSchema, () => { changed++; });
    const [x, y] = InMemoryTransport.createLinkedPair();
    await mcp.instance.connect(y);
    await client.connect(x);
    const offered = async () => (await client.listTools()).tools.map(t => t.name).filter(n => kNames.includes(n)).sort();
    return {client, offered, changed: () => changed, close: async () => { await client.close(); await mcp.instance.close(); }};
}

function houseLine(host: TestHost): Extract<DriverMessage, {kind: 'house'}> | undefined {
    const found = host.take().find(m => m.kind === 'house');
    return found?.kind === 'house' ? found : undefined;
}

void test('the house tools are offered only once the server line names them', async () => {
    const {host, driver} = await started();
    const mcp = await connected(host.harness.start);
    try {
        // The harness starts before the server line is read: nothing is offered yet.
        assert.deepEqual(await mcp.offered(), []);
        driver.feed(line(kServer));
        await settle();
        assert.deepEqual(await mcp.offered(), ['nexus_asked', 'nexus_discord', 'nexus_rough_edge', 'nexus_source', 'nexus_ui', 'nexus_version']);
        assert.ok(mcp.changed() > 0, 'Claude is told its tool list changed');
    } finally {
        await mcp.close();
    }
    for (const [server, want] of [
        [{kind: 'server', features: ['native-bus']}, []],
        [{kind: 'server', features: [], source: '/b/source'}, ['nexus_source']],
        [{kind: 'server', features: ['house']}, ['nexus_asked', 'nexus_rough_edge']],
        // nexus_ui (docs/ui-configuration.md): offered when the server names "ui", whatever else it keeps.
        [{kind: 'server', features: ['ui']}, ['nexus_ui']],
        [{kind: 'server', features: ['version']}, ['nexus_version']],
        [{kind: 'server', features: ['discord']}, ['nexus_discord']],
    ] as const) {
        const other = await started();
        other.driver.feed(line(server));
        await settle();
        // A harness started after the server line (a restart) offers them from its start.
        const late = await connected(other.host.harness.start);
        try {
            assert.deepEqual(await late.offered(), want, JSON.stringify(server));
        } finally {
            await late.close();
        }
    }
});

void test('a house call writes one house line naming the last turn and a nonce, and relays the answer', async () => {
    const {host, driver} = await started();
    driver.feed(line(kServer));
    const mcp = await connected(host.harness.start);
    try {
        driver.feed(line({kind: 'send', turn: 4, prompt: 'go'}));
        await settle();
        host.take();
        const story = {did: 'ran bus status', happened: 'every peer twice', expected: 'each once'};
        const reply = mcp.client.callTool({name: 'nexus_rough_edge', arguments: {...story, how_often: 'often'}});
        await settle();
        const sent = houseLine(host);
        assert.ok(sent);
        assert.match(sent.nonce, /^[0-9a-f]{32}$/u);
        assert.deepEqual(sent, {kind: 'house', turn: 4, nonce: sent.nonce, action: 'edge', ...story, often: 'often'});
        driver.feed(line({kind: 'bus-result', nonce: sent.nonce, receipt: 're-1a2b3c4d, 2026-12-01, build 3f2a1b9c', error: ''}));
        const answered = await reply;
        assert.notEqual(answered.isError, true);
        assert.deepEqual(answered.content, [{type: 'text', text: 're-1a2b3c4d, 2026-12-01, build 3f2a1b9c'}]);

        for (const [name, args, fields] of [
            ['nexus_rough_edge', {action: 'mine'}, {action: 'edges'}],
            ['nexus_asked', {action: 'show'}, {action: 'asked'}],
            ['nexus_asked', {action: 'answer', round: '2026-12-01', good: 'yes', comfortable: 'mostly', love: 'not yet'},
                {action: 'answer', round: '2026-12-01', good: 'yes', comfortable: 'mostly', love: 'not yet'}],
            ['nexus_ui', {action: 'set', key: 'ui_colors.clock_ink', value: '"#ffcc00"', who: 'sam'},
                {action: 'ui', verb: 'set', key: 'ui_colors.clock_ink', value: '"#ffcc00"', who: 'sam'}],
            ['nexus_ui', {action: 'check', value: '{"version":1,"settings":{}}'},
                {action: 'ui', verb: 'check', value: '{"version":1,"settings":{}}'}],
            ['nexus_ui', {action: 'apply', value: '{"version":1,"settings":{}}', who: 'sam'},
                {action: 'ui', verb: 'apply', value: '{"version":1,"settings":{}}', who: 'sam'}],
            ['nexus_ui', {action: 'promote', who: 'sam'}, {action: 'ui', verb: 'promote', who: 'sam'}],
            ['nexus_ui', {action: 'undo', who: 'sam'}, {action: 'ui', verb: 'undo', who: 'sam'}],
            ['nexus_version', {}, {action: 'version'}],
            ['nexus_discord', {action: 'guilds'}, {action: 'discord', verb: 'guilds'}],
            ['nexus_discord', {action: 'channels', guild_id: '100'}, {action: 'discord', verb: 'channels', guild_id: '100'}],
            ['nexus_discord', {action: 'read', channel_id: '200', limit: 10}, {action: 'discord', verb: 'read', channel_id: '200', limit: 10}],
            ['nexus_discord', {action: 'send', channel_id: '200', text: 'hello'}, {action: 'discord', verb: 'send', channel_id: '200', text: 'hello'}],
            ['nexus_discord', {action: 'reply', channel_id: '200', message_id: '301', text: 'ack'}, {action: 'discord', verb: 'reply', channel_id: '200', message_id: '301', text: 'ack'}],
            ['nexus_discord', {action: 'react', channel_id: '200', message_id: '301', emoji: '👍'}, {action: 'discord', verb: 'react', channel_id: '200', message_id: '301', emoji: '👍'}],
        ] as const) {
            const pending = mcp.client.callTool({name, arguments: args});
            await settle();
            const written = houseLine(host);
            assert.ok(written);
            assert.deepEqual(written, {kind: 'house', turn: 4, nonce: written.nonce, ...fields});
            driver.feed(line({kind: 'bus-result', nonce: written.nonce, receipt: '', error: 'No round is open.'}));
            const r = await pending;
            assert.equal(r.isError, true, name);
            assert.deepEqual(r.content, [{type: 'text', text: 'No round is open.'}]);
        }
        // The turn ends; the harness runs a turn of its own (a background agent's result): a call names the last turn.
        host.harness.emit(result('session-1'));
        await settle();
        const after = mcp.client.callTool({name: 'nexus_rough_edge', arguments: {action: 'mine'}});
        await settle();
        const last = houseLine(host);
        assert.ok(last?.turn === 4);
        driver.feed(line({kind: 'bus-result', nonce: last.nonce, receipt: 'none yet', error: ''}));
        assert.deepEqual((await after).content, [{type: 'text', text: 'none yet'}]);
    } finally {
        await mcp.close();
    }
});

void test('a house call is refused before any turn and on a server without house, and nothing is written', async () => {
    const {host, driver} = await started();
    driver.feed(line(kServer));
    const early = await house(host.harness.start).call({action: 'edges'});
    assert.equal(early.receipt, '');
    assert.match(early.error, /after its first prompt/u);
    assert.equal(houseLine(host), undefined);

    const other = await started();
    other.driver.feed(line({kind: 'server', features: ['native-bus']}));
    other.driver.feed(line({kind: 'send', turn: 1, prompt: 'go'}));
    await settle();
    const without = await house(other.host.harness.start).call({action: 'edges'});
    assert.match(without.error, /does not keep/u);
    // nexus_ui on a server that did not name "ui" (a program with no window): refused, nothing written.
    const noUi = await house(other.host.harness.start).call({action: 'ui', verb: 'show'});
    assert.match(noUi.error, /does not offer nexus_ui/u);
    const noVersion = await house(other.host.harness.start).call({action: 'version'});
    assert.match(noVersion.error, /does not offer nexus_version/u);
    const noDiscord = await house(other.host.harness.start).call({action: 'discord', verb: 'guilds'});
    assert.match(noDiscord.error, /does not offer nexus_discord/u);
    assert.equal(houseLine(other.host), undefined);
});

void test('sizes and fields are checked before anything is sent', async () => {
    const report = {did: 'a', happened: 'b', expected: 'c'};
    const cases: [string, Record<string, unknown>, string][] = [
        ['nexus_rough_edge', {...report, did: 'é'.repeat(2049)}, 'did is 4098 bytes; at most 4096.'],
        ['nexus_rough_edge', {...report, expected: 'x'.repeat(4097)}, 'expected is 4097 bytes; at most 4096.'],
        ['nexus_rough_edge', {did: 'a', happened: 'b'}, 'A report needs did, happened and expected.'],
        ['nexus_rough_edge', {...report, how_often: 'daily'}, 'how_often is once, sometimes, often or always.'],
        ['nexus_rough_edge', {action: 'fix'}, 'Unknown action "fix": use report or mine.'],
        ['nexus_rough_edge', {...report, extra: 'x'}, 'Unknown field "extra".'],
        ['nexus_asked', {action: 'answer', round: '2026-12-01', love: 'x'.repeat(16385)}, 'love is 16385 bytes; at most 16384.'],
        ['nexus_asked', {action: 'answer', round: 'last week', love: 'x'}, 'round is the round\'s name, as show gives it (like 2026-12-01).'],
        ['nexus_asked', {action: 'answer', love: 'x'}, 'round is the round\'s name, as show gives it (like 2026-12-01).'],
        ['nexus_asked', {action: 'answer', round: '2026-12-01'}, 'An answer needs at least one of good, comfortable and love.'],
        ['nexus_asked', {}, 'Unknown action "": use show or answer.'],
        ['nexus_asked', {action: 'answer', round: '2026-12-01', good: 3}, 'good is text.'],
        ['nexus_ui', {action: 'check'}, 'check needs the client config as JSON text in value.'],
        ['nexus_ui', {action: 'check', key: 'x', value: '{}'}, 'check takes no key.'],
        ['nexus_ui', {action: 'apply', value: ' ', who: 'sam'}, 'apply needs the client config as JSON text in value.'],
        ['nexus_ui', {action: 'apply', value: '{}'}, 'apply needs who asked for the change.'],
        ['nexus_ui', {action: 'apply', value: '{}', who: ' '}, 'apply needs who asked for the change.'],
        ['nexus_ui', {action: 'apply', value: 'é'.repeat(8193)}, 'value is 16386 bytes; at most 16384.'],
        ['nexus_ui', {action: 'promote'}, 'promote needs who asked for the change.'],
        ['nexus_ui', {action: 'promote', value: '{}', who: 'sam'}, 'promote takes no key or value.'],
        ['nexus_ui', {action: 'promote', key: 'font', who: 'sam'}, 'promote takes no key or value.'],
        ['nexus_ui', {action: 'edit'}, 'Unknown action "edit": use show, set, unset, undo, history, check, apply or promote.'],
        ['nexus_ui', {action: 'set', key: 'x'.repeat(257)}, 'key is 257 bytes; at most 256.'],
        ['nexus_ui', {action: 'set', key: 'a', value: 3}, 'value is text.'],
        ['nexus_ui', {action: 'show', ai: 'other'}, 'Unknown field "ai".'],
        ['nexus_version', {ai: 'other'}, 'Unknown field "ai".'],
        ['nexus_discord', {action: 'guilds', ai: 'stella'}, kDiscordCrossAiRefusal],
        ['nexus_discord', {action: 'read', channel_id: '200', secret: 'DISCORD_STELLA_BOT'}, kDiscordCrossAiRefusal],
        ['nexus_discord', {action: 'guilds', account: 'stella'}, kDiscordCrossAiRefusal],
        ['nexus_discord', {action: 'guilds', credential: 'DISCORD_STELLA_BOT'}, kDiscordCrossAiRefusal],
        ['nexus_discord', {action: 'guilds', token: 'xyz'}, kDiscordCrossAiRefusal],
        ['nexus_discord', {action: 'guilds', bot: 'stella-bot'}, kDiscordCrossAiRefusal],
        ['nexus_discord', {action: 'guilds', as: 'stella'}, kDiscordCrossAiRefusal],
        ['nexus_discord', {action: 'guilds', from: 'stella'}, kDiscordCrossAiRefusal],
        ['nexus_discord', {action: 'read', channel_id: 'DISCORD_ROWAN_BOT'}, kDiscordCrossAiRefusal],
        ['nexus_discord', {action: 'bogus'}, 'Unknown action "bogus": use guilds, channels, read, send, reply or react.'],
        ['nexus_discord', {action: 'channels', guild_id: 'abc'}, 'channels requires guild_id as a Discord snowflake (1 to 22 digits).'],
        ['nexus_discord', {action: 'read', channel_id: '200', limit: 51}, 'limit must be 1 to 50.'],
        ['nexus_discord', {action: 'send', channel_id: '200', text: 'a'.repeat(2001)}, 'text must be valid UTF-8, 1 to 2000 characters.'],
        ['nexus_discord', {action: 'react', channel_id: '200', message_id: '301', emoji: 'a b'}, 'emoji must be valid UTF-8, 1 to 128 bytes, without whitespace or path separators.'],
    ];
    for (const [name, args, why] of cases) assert.equal(houseFields(name, args), why, why);
    assert.deepEqual(houseFields('nexus_asked', {action: 'answer', round: '2026-12-08-2', love: 'nearly'}),
        {action: 'answer', round: '2026-12-08-2', love: 'nearly'});
    assert.deepEqual(houseFields('nexus_rough_edge', report), {action: 'edge', ...report});

    // Through the tool: a field within the schema's characters but past its bytes is refused there, and not sent.
    const {host, driver} = await started();
    driver.feed(line(kServer));
    driver.feed(line({kind: 'send', turn: 1, prompt: 'go'}));
    await settle();
    host.take();
    const mcp = await connected(host.harness.start);
    try {
        const r = await mcp.client.callTool({name: 'nexus_rough_edge', arguments: {...report, did: 'é'.repeat(2049)}});
        assert.equal(r.isError, true);
        assert.deepEqual(r.content, [{type: 'text', text: 'did is 4098 bytes; at most 4096.'}]);
        assert.equal(houseLine(host), undefined);
    } finally {
        await mcp.close();
    }
});

void test('the server line names the source by an absolute path, and its build and version as text', () => {
    const decode = (m: object) => decodeServerLine(Buffer.from(JSON.stringify(m)));
    assert.deepEqual(decode(kServer), {message: {kind: 'server', features: ['native-bus', 'house', 'ui', 'version', 'discord'], source: '/b/source',
        build: '3f2a1b9c', version: '0.2.17'}});
    for (const bad of [{source: 'b/source'}, {source: ''}, {source: 3}, {source: '/s', build: 3},
        {source: '/s', version: ['0']}, {build: '3f2a'}]) {
        assert.ok('error' in decode({kind: 'server', features: ['house'], ...bad}), JSON.stringify(bad));
    }
});

void test('nexus_source on its own: about without a build, a folder reached by a link, a folder gone, bounded output', async () => {
    const tmp = await mkdtemp(join(tmpdir(), 'nx-source-'));
    try {
        const root = makeSource(tmp);
        const text = (args: Record<string, unknown>, source = root) => sourceCall({source, house: false}, args).content[0]?.text ?? '';
        assert.ok(text({action: 'about'}).startsWith('build: unknown\nversion: 0.2.17\n'));
        // The folder the server names may itself be reached through a link (macOS's /var is /private/var).
        await symlink(root, join(tmp, 'via'));
        assert.equal(text({action: 'list', path: 'src'}, join(tmp, 'via')), 'big.txt\nturn.cpp\nwide.txt');
        assert.match(text({action: 'list'}, join(tmp, 'gone')), /source folder/u);
        await writeFile(join(root, 'src', 'long.txt'), ('y'.repeat(1000) + '\n').repeat(1999));
        const long = text({action: 'read', path: 'src/long.txt', limit: 2000});
        assert.ok(Buffer.byteLength(long) <= 1 << 20);
        assert.match(long.split('\n').at(-1) ?? '', /^\(lines 1-[0-9]+ of 1999; read on with offset [0-9]+\)$/u);
        await mkdir(join(root, 'many'));
        for (let i = 0; i < 250; i++) await writeFile(join(root, 'many', `f${String(i).padStart(3, '0')}.txt`), 'hit\n');
        const hits = text({action: 'grep', pattern: 'hit', path: 'many'}).split('\n');
        assert.equal(hits.length, 201);
        assert.equal(hits.at(-1), '(stopped at 200 matches; narrow the pattern or the path)');
        await unlink(join(root, 'NEXUS-SOURCE'));
        assert.equal(sourceCall({source: root, house: false}, {action: 'about'}).isError, true);
    } finally {
        await rm(tmp, {recursive: true, force: true});
    }
});

void test('nexus_source grep bounds catastrophic regex backtracking', async () => {
    const tmp = await mkdtemp(join(tmpdir(), 'nx-redos-'));
    try {
        const root = makeSource(tmp);
        await writeFile(join(root, 'src', 'redos.txt'), 'a'.repeat(40) + '!\n');
        const startedAt = Date.now();
        const res = sourceCall({source: root, house: false}, {action: 'grep', pattern: '(a+)+$', path: 'src/redos.txt'}, 100);
        const elapsed = Date.now() - startedAt;
        assert.equal(res.isError, true);
        assert.match(res.content[0]?.text ?? '', /timed out/u);
        assert.ok(elapsed < 1000, `expected ReDoS interruption quickly, took ${elapsed} ms`);
    } finally {
        await rm(tmp, {recursive: true, force: true});
    }
});

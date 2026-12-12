// Native bus conformance alongside drivers/rpc/test_bus_cases.py. The durable store owns
// retry suppression (tests/store/durable_test.cpp). The driver gets one peer send per delivery.
import assert from 'node:assert/strict';
import {readFileSync} from 'node:fs';
import {test} from 'node:test';

import {nativeBusTool, type PeerMessage} from '../../src/bus-sender.js';
import {result} from '../fake-harness.js';
import {line, settle, started} from './host.js';

interface Epoch {
    name: string;
    send: {kind: 'send'; turn: number; peer: true; prompt: string};
    calls: {args: PeerMessage; receipt: string; error: string}[];
}

const corpus = JSON.parse(readFileSync(new URL('../../../../../tests/driver/bus_cases.json', import.meta.url), 'utf8')) as
    {harnesses: string[]; epochs: Epoch[]};

void test('native bus delivers each peer turn once and threads replies across restart', async (t) => {
    t.mock.timers.enable({apis: ['setTimeout']});
    assert.ok(corpus.harnesses.includes('claude'));
    assert.ok(corpus.epochs.length >= 2);
    const prompts: string[] = [];
    for (const {name, send, calls} of corpus.epochs) {
        const {host, driver} = await started(prompts.length === 0 ? {} : {resume: 'session-1'});
        driver.feed(line({kind: 'server', features: ['native-bus']}));
        await settle();
        assert.deepEqual(host.harness.prompts, [], name);
        driver.feed(line(send));
        await settle();
        assert.deepEqual(host.harness.prompts, [send.prompt], name);
        const mail = host.harness.start.sendMail;
        assert.ok(mail);
        const tool = nativeBusTool(mail);
        const nonces = new Set<string>();
        for (const {args, receipt, error} of calls) {
            const answer = tool.handler({...args}, {});
            await settle();
            const sends = host.take().filter(m => m.kind === 'bus-send');
            assert.equal(sends.length, 1, name);
            const sent = sends[0];
            assert.ok(sent);
            assert.ok(!nonces.has(sent.nonce), name);
            nonces.add(sent.nonce);
            assert.match(sent.nonce, /^[a-f0-9]{32}$/u);
            assert.deepEqual(sent, {kind: 'bus-send', turn: send.turn, nonce: sent.nonce, ...args}, name);
            driver.feed(line({kind: 'bus-result', nonce: '0'.repeat(32), receipt: 'wrong', error: ''}));
            driver.feed(line({kind: 'bus-result', nonce: sent.nonce, receipt, error}));
            const reply = await answer;
            assert.equal(reply.isError, Boolean(error), name);
            assert.deepEqual(reply.content, [{type: 'text', text: error || receipt}], name);
        }
        host.harness.emit(result('session-1'));
        await settle();
        const output = host.take();
        assert.deepEqual(output.filter(m => m.kind === 'done').map(m => m.turn), [send.turn], name);
        assert.ok(!output.some(m => m.kind === 'wake' || m.kind === 'bus-send'), name);
        prompts.push(...host.harness.prompts);
    }
    assert.deepEqual(prompts, corpus.epochs.map(e => e.send.prompt));
});

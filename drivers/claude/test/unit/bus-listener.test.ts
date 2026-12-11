import assert from 'node:assert/strict';
import { type spawn } from 'node:child_process';
import { EventEmitter } from 'node:events';
import { Duplex, PassThrough } from 'node:stream';
import { test } from 'node:test';
import type { Socket } from 'node:net';

import { busListenerHandler } from '../../src/bus-listener.js';

function fakeSocket() {
    const written: string[] = [];
    const s = new Duplex({
        read() { /* nothing */ },
        write(chunk: Buffer, _enc, done) { written.push(chunk.toString('utf8')); done(); },
    });
    return { socket: s as unknown as Socket, written };
}

void test('busListenerHandler releases occupied when spawn emits error without close', () => {
    const spawned: EventEmitter[] = [];
    const handler = busListenerHandler('emma', '127.0.0.1:6379', (() => {
        const child = Object.assign(new EventEmitter(), {
            stdout: new PassThrough(),
            stderr: new PassThrough(),
            kill: () => true,
        });
        spawned.push(child);
        return child;
    }) as unknown as typeof spawn);

    const first = fakeSocket();
    handler(first.socket);
    assert.equal(spawned.length, 1);
    spawned[0]?.emit('error', new Error('ENOENT'));
    assert.match(first.written.join(''), /Could not launch nova-bus/);

    const second = fakeSocket();
    handler(second.socket);
    assert.equal(spawned.length, 2);
    assert.doesNotMatch(second.written.join(''), /already has a listener/);
});

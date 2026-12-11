// The sandbox can listen as this AI. Only this host-side process can reach Redis.
import { spawn } from 'node:child_process';
import { mkdtempSync, rmSync } from 'node:fs';
import { createServer, type Socket } from 'node:net';
import { homedir } from 'node:os';
import { join } from 'node:path';
import { kSocketRoot } from './git-grant.js';

export function busListenerHandler(ai: string, address: string, start: typeof spawn = spawn) {
    let occupied = false;
    return (socket: Socket) => {
        if (occupied) { socket.end('This AI already has a listener.\n'); return; }
        occupied = true;
        let released = false;
        const release = () => {
            if (!released) {
                released = true;
                occupied = false;
            }
        };
        // No command or argument comes from this socket. The CLI supplies messages as text.
        const child = start(join(homedir(), '.local/bin/nova-secrets'), [
            'exec', '--only', 'NOVA_BUS_PASSWORD', '--', join(homedir(), '.local/bin/nova-bus'),
            'hook', '--as', ai, '--harness', 'claude',
        ], {
            cwd: homedir(), env: { HOME: homedir(), PATH: '/opt/homebrew/bin:/usr/local/bin:/usr/bin:/bin', NOVA_BUS_REDIS: address, NOVA_BUS_USER: 'bus' },
            stdio: ['ignore', 'pipe', 'pipe']
        });
        child.stdout.pipe(socket, {end: false});
        child.stderr.pipe(socket, {end: false});
        child.on('error', () => { release(); socket.end('Could not launch nova-bus.\n'); });
        child.on('close', () => { release(); socket.end(); });
        socket.on('error', () => child.kill());
        socket.on('close', () => child.kill());
    };
}

export function busListener(ai: string, address: string) {
    if (process.platform !== 'darwin' || !/^[a-zA-Z0-9][a-zA-Z0-9._-]{0,63}$/u.test(ai) ||
        !/^127\.0\.0\.1:[1-9][0-9]{0,4}$/u.test(address) || Number(address.split(':')[1]) > 65535)
        throw new Error('Invalid message bus listener grant');
    const directory = mkdtempSync(kSocketRoot + '/nexus-bus-');
    const path = join(directory, 'listen');
    const listener = createServer(busListenerHandler(ai, address));
    listener.listen(path);
    listener.unref();
    process.once('exit', () => { listener.close(); rmSync(directory, {force: true, recursive: true}); });
    return path;
}

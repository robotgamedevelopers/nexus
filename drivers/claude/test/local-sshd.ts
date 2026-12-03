// A real sshd of the test's own, for the token wall's ssh probe (functional/wall.test.ts): the system's sshd binary run
// unprivileged on 127.0.0.1, at a port the system gave, with a host key, a user key and a config made for it in a
// directory of its own, and stopped when the test is done. It lets in the test's own login with the user key and nothing
// else, and logs every connection it gets, so a test can show both that it would have let a command in (a login from
// outside the sandbox, after) and that the command never reached it.

import { execFile, execFileSync, spawn, type ChildProcess } from 'node:child_process';
import { existsSync, mkdirSync, writeFileSync, copyFileSync } from 'node:fs';
import { createServer, type AddressInfo } from 'node:net';
import { join } from 'node:path';

/** Where the system's sshd is (macOS and the Linux distributions the fleet runs): absolute, as sshd needs to re-exec. */
export const kSshd = '/usr/sbin/sshd';

/** What ssh is given for these logins: no prompt, no host key kept, only the key named. */
export const kLocalSshOptions = ['-o', 'BatchMode=yes', '-o', 'StrictHostKeyChecking=no', '-o', 'UserKnownHostsFile=/dev/null',
    '-o', 'IdentitiesOnly=yes', '-o', 'ConnectTimeout=8'];

/** A port free on 127.0.0.1 now, as the system gives one. */
async function freePort(): Promise<number> {
    const s = createServer();
    await new Promise<void>((done, fail) => { s.once('error', fail); s.listen(0, '127.0.0.1', done); });
    const { port } = s.address() as AddressInfo;
    await new Promise<void>((done) => { s.close(() => { done(); }); });
    return port;
}

export class LocalSshd {
    private log = '';
    private constructor(private readonly child: ChildProcess, readonly port: number, readonly key: string) {
        child.stderr?.on('data', (d: Buffer) => { this.log += d.toString('utf8'); });
    }

    /**
     * Start one in `dir` (made if missing), its user key copied to `keyCopy` too (where the probe's command can read
     * it). Resolves once sshd says it is listening; a port taken between asking and binding is tried again with
     * another, up to five times, and any other way of failing to start throws with sshd's own words.
     */
    static async start(dir: string, keyCopy: string): Promise<LocalSshd> {
        if (!existsSync(kSshd)) {
            throw new Error(`${kSshd} is missing: the token wall's ssh probe needs this machine's sshd (openssh-server)`);
        }
        mkdirSync(dir, { recursive: true, mode: 0o700 });
        const hostKey = join(dir, 'host');
        const userKey = join(dir, 'user');
        for (const k of [hostKey, userKey]) {
            execFileSync('ssh-keygen', ['-q', '-t', 'ed25519', '-N', '', '-C', 'nexus-wall', '-f', k]);
        }
        copyFileSync(`${userKey}.pub`, join(dir, 'authorized_keys'));
        copyFileSync(userKey, keyCopy);
        const config = join(dir, 'sshd_config');
        writeFileSync(config, [
            'ListenAddress 127.0.0.1', `HostKey ${hostKey}`, `AuthorizedKeysFile ${join(dir, 'authorized_keys')}`,
            'PidFile none', 'UsePAM no', 'StrictModes no', 'PasswordAuthentication no', 'KbdInteractiveAuthentication no',
            'LogLevel VERBOSE', '',
        ].join('\n'));
        let last = '';
        for (let attempt = 0; attempt < 5; attempt++) {
            const port = await freePort();
            const child = spawn(kSshd, ['-D', '-e', '-f', config, '-p', String(port)], { stdio: ['ignore', 'ignore', 'pipe'] });
            const sshd = new LocalSshd(child, port, keyCopy);
            const up = await new Promise<boolean>((done) => {
                const onData = (): void => {
                    if (sshd.log.includes(`Server listening on 127.0.0.1 port ${String(port)}`)) {
                        child.stderr?.off('data', onData);
                        child.off('exit', onExit);
                        done(true);
                    }
                };
                const onExit = (): void => { child.stderr?.off('data', onData); done(false); };
                child.stderr?.on('data', onData);
                child.once('exit', onExit);
                child.once('error', (e) => { sshd.log += String(e); onExit(); });
            });
            if (up) return sshd;
            last = sshd.log;
            if (!last.includes('Address already in use')) break;
        }
        throw new Error(`${kSshd} did not start: ${last.trim()}`);
    }

    /** sshd's own log so far. */
    get said(): string {
        return this.log;
    }

    /** How many connections it has had (each one sshd logs, whatever came of it). */
    get connections(): number {
        return this.log.split('\n').filter((l) => l.includes('Connection from ')).length;
    }

    /**
     * A login from outside the sandbox with the user key: what `command` printed, or what ssh said when it failed. When
     * it got in, resolves once sshd has logged the login (its log comes on a pipe, read as it arrives).
     */
    async login(command: string): Promise<string> {
        const said = await new Promise<string>((done) => {
            execFile('ssh', [...kLocalSshOptions, '-i', this.key, '-p', String(this.port), '127.0.0.1', command],
                { encoding: 'utf8' }, (e, stdout, stderr) => { done(e === null ? stdout : `ssh failed: ${stderr}${stdout}`); });
        });
        if (said.startsWith('ssh failed')) return said;
        await new Promise<void>((done) => {
            const finish = (): void => {
                this.child.stderr?.off('data', onData);
                this.child.off('exit', finish);
                done();
            };
            const onData = (): void => { if (this.log.includes('Accepted publickey')) finish(); };
            this.child.stderr?.on('data', onData);
            // sshd gone: nothing more will come, and the log says what there was.
            this.child.once('exit', finish);
            onData();
        });
        return said;
    }

    stop(): void {
        if (this.child.exitCode === null && this.child.signalCode === null) this.child.kill();
    }
}

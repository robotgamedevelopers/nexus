// The extra routes' grant end to end (src/git-grant.ts serveRouteRequest, gitExtraRewrites, gitExtraEnv and
// bin/git-remote-nexusgit): the AI's own git, with the environment the grant gives it, pushes through the helper and a
// real unix socket served by the driver's decision. A local bare repository per repository stands in for the host, and
// the driver's ssh is replaced by the host's own git-receive-pack on that bare repository, so nothing leaves the
// machine. A listed repository and one of a listed owner are reached, each its own; a repository no route lists, a
// look-alike owner and an owner in another case are refused with the driver's Git error packet, and git ends at once.
// A functional test (real processes, real sockets): `npm run test:functional`, never in the unit tests. It needs git
// and /usr/bin/nc with -U.

import assert from 'node:assert/strict';
import { execFileSync, spawn, spawnSync } from 'node:child_process';
import { existsSync, mkdtempSync, rmSync, writeFileSync } from 'node:fs';
import { createServer } from 'node:net';
import { tmpdir } from 'node:os';
import { dirname, join } from 'node:path';
import { fileURLToPath } from 'node:url';
import { test } from 'node:test';

import { gitExtraEnv, gitExtraRewrites, gitRoutes, serveRouteRequest } from '../../src/git-grant.js';

const kMas = 'git-mas.tailbd3740.ts.net';
// From dist/test/functional to the driver's own bin/, where the helper is.
const kBin = join(dirname(fileURLToPath(import.meta.url)), '../../../bin');

void test('the AI\'s git reaches exactly the extra routes\' repositories through the helper', {
    skip: !existsSync('/usr/bin/nc') || spawnSync('git', ['--version']).status !== 0,
}, async () => {
    const root = mkdtempSync(join(tmpdir(), 'nexus-git-extra-'));
    try {
        const names = ['mas-bandwidth/ideas', 'robotgamedevelopers/nexus'];
        const bare = (name: string) => join(root, name.replace('/', '_') + '.git');
        for (const name of names) execFileSync('git', ['init', '-q', '--bare', bare(name)]);
        const work = join(root, 'work');
        execFileSync('git', ['init', '-q', '-b', 'main', work]);
        writeFileSync(join(work, 'a'), 'a\n');
        const git = ['-C', work, '-c', 'user.name=T', '-c', 'user.email=t@example.invalid'];
        execFileSync('git', [...git, 'add', 'a']);
        execFileSync('git', [...git, 'commit', '-qm', 'a']);
        const routes = gitRoutes([JSON.stringify({host: kMas, user: 'git', port: 22, host_key: kMas, alias: 'git-mas-rowan',
            repositories: ['mas-bandwidth/ideas', 'robotgamedevelopers/*']})]);
        const started: string[][] = [];
        const sockets = join(root, 's');
        execFileSync('mkdir', ['-m', '700', sockets]);
        const servers = ['git-upload-pack', 'git-receive-pack'].map(service => {
            const server = createServer({allowHalfOpen: true}, socket => {
                serveRouteRequest(socket, service, routes, args => {
                    started.push(args);
                    // The host's own service on the repository the driver decided, in place of ssh to it.
                    const repository = (args[args.length - 1] ?? '').split(' ')[1]?.replace(/\.git$/u, '') ?? '';
                    return spawn(service, [bare(repository)], {stdio: ['pipe', 'pipe', 'inherit']});
                });
            });
            server.listen(join(sockets, service));
            return server;
        });
        const env: Record<string, string> = {
            ...gitExtraEnv({}, gitExtraRewrites(routes.extras), sockets),
            PATH: kBin + ':' + (process.env['PATH'] ?? '/usr/bin:/bin'), HOME: root, GIT_CONFIG_GLOBAL: '/dev/null',
            GIT_CONFIG_NOSYSTEM: '1', GIT_SSH_COMMAND: '/bin/false', GIT_TERMINAL_PROMPT: '0',
        };
        const push = (url: string) => new Promise<{code: number | null; err: string}>(resolve => {
            const child = spawn('git', [...git, 'push', '-q', url, 'main'], {env, stdio: ['ignore', 'ignore', 'pipe']});
            let err = '';
            child.stderr.on('data', (chunk: Buffer) => { err += chunk.toString(); });
            child.on('close', code => { resolve({code, err}); });
        });
        for (const url of ['git@' + kMas + ':mas-bandwidth/ideas.git', 'ssh://git@' + kMas + '/robotgamedevelopers/nexus']) {
            const {code, err} = await push(url);
            assert.equal(code, 0, url + ': ' + err);
        }
        for (const url of ['git@' + kMas + ':mas-bandwidth/other.git', 'git@' + kMas + ':robotgamedevelopers-evil/nexus.git',
            kMas + ':Robotgamedevelopers/nexus.git']) {
            const {code, err} = await push(url);
            assert.notEqual(code, 0, url);
            assert.ok(err.includes('remote error: nexus: refused: Not a repository this AI\'s routes reach on that git host.'), err);
        }
        for (const server of servers) server.close();
        const head = execFileSync('git', ['-C', work, 'rev-parse', 'main']).toString();
        for (const name of names)
            assert.equal(execFileSync('git', ['-C', bare(name), 'rev-parse', 'main']).toString(), head, name);
        assert.deepEqual(started.map(args => args[args.length - 1]),
            ['git-receive-pack mas-bandwidth/ideas.git', 'git-receive-pack robotgamedevelopers/nexus.git']);
        for (const args of started)
            assert.deepEqual(args.slice(5, 10), ['-oHostname=' + kMas, '-oHostKeyAlias=' + kMas, '-p', '22', 'git@git-mas-rowan']);
    } finally {
        rmSync(root, {recursive: true, force: true});
    }
});

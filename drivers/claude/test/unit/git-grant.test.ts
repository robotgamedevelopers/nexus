// The git grant's pure parts (git-grant.ts): github.com's remote, ssh arguments and git settings, exactly as they were
// before a second git host existed; and a route to a second host of the server's closed list (docs/policy.md "Git
// hosts"): the launcher's object read strictly, ssh to that host alone on the AI's own alias, and only its home's URLs
// rewritten; and one connection's wiring over in-memory streams. No sockets, no processes, no files, no network, no
// clock.

import assert from 'node:assert/strict';
import { test } from 'node:test';

import { EventEmitter } from 'node:events';
import { Duplex, PassThrough } from 'node:stream';

import { readFileSync } from 'node:fs';

import { gitError, gitExtraEnv, gitExtraRewrites, gitGrantEnv, gitHubRemote, gitHubSshArgs, gitRoute, gitRouteRequest, gitRoutes,
    gitRouteSources, gitRouteSshArgs, isRepoPattern, pipeGit, repoMatches, serveRouteRequest } from '../../src/git-grant.js';
import { parseArguments } from '../../src/driver.js';

// The shared cases of git hosts and their routes (tests/policy/git_host_cases.json), from dist/test/unit to the
// repository's root: the launcher, the server rules and the rpc driver answer them too.
const kCases = JSON.parse(readFileSync(new URL('../../../../../tests/policy/git_host_cases.json', import.meta.url), 'utf8')) as {
    route_requests: {routes: string[]; asks: {asked: string; host?: string; repository?: string; refused?: string}[]};
    bad_routes: string[];
};

const kMas = 'git-mas.tailbd3740.ts.net';
const kRoute = {host: kMas, user: 'git', port: 22, host_key: kMas, alias: 'git-mas-rowan', repository: 'mas-bandwidth/rowan'};
const kExtra = {host: kMas, user: 'git', port: 22, host_key: kMas, alias: 'git-mas-rowan',
    repositories: ['mas-bandwidth/ideas', 'robotgamedevelopers/*']};

void test('github.com\'s remote is git@<alias>:<owner>/<repo>.git and nothing else', () => {
    assert.deepEqual(gitHubRemote('git@github-rowan:robotgamedevelopers/nexus.git'), {alias: 'github-rowan', repo: 'robotgamedevelopers/nexus.git'});
    assert.deepEqual(gitHubRemote('git@github.com:mas-bandwidth/stella.git'), {alias: 'github.com', repo: 'mas-bandwidth/stella.git'});
    for (const bad of ['git@github.com:mas-bandwidth/stella', 'https://github.com/o/r.git', 'ssh://git@github.com/o/r.git',
        'root@github.com:o/r.git', 'git@-oProxyCommand=id:o/r.git', 'git@a..b:o/r.git', 'git@github.com:o/../r.git',
        'git@github.com:o/r.git x', 'git@GitHub.com:o/r.git', 'git@github.com:/o/r.git', 'git@github.com:a/b/c.git', ''])
        assert.equal(gitHubRemote(bad), undefined, bad);
});

void test('github.com is reached exactly as before a second host existed', () => {
    assert.deepEqual(gitHubSshArgs('github-rowan', 'git-upload-pack', 'robotgamedevelopers/nexus.git'),
        ['-T', '-oBatchMode=yes', '-oStrictHostKeyChecking=yes', '-oClearAllForwardings=yes', '-oForwardAgent=no',
            '-oHostname=github.com', '-p', '22', 'git@github-rowan', 'git-upload-pack robotgamedevelopers/nexus.git']);
    // One rewrite, after the settings the environment already gives, and where the helper finds the sockets.
    assert.deepEqual(gitGrantEnv({PATH: '/bin', GIT_CONFIG_COUNT: '1', GIT_CONFIG_KEY_0: 'core.hooksPath', GIT_CONFIG_VALUE_0: '/hooks'},
        ['git@github-rowan:o/r.git'], false, '/private/var/tmp/nexus-git-x'),
        {PATH: '/bin', GIT_CONFIG_COUNT: '2', GIT_CONFIG_KEY_0: 'core.hooksPath', GIT_CONFIG_VALUE_0: '/hooks',
            GIT_CONFIG_KEY_1: 'url.nexusgit::home.insteadOf', GIT_CONFIG_VALUE_1: 'git@github-rowan:o/r.git',
            NEXUS_GIT_SOCKET_DIR: '/private/var/tmp/nexus-git-x'});
    assert.deepEqual(gitGrantEnv({}, ['git@github.com:o/r.git'], true, '/d'),
        {GIT_CONFIG_COUNT: '1', GIT_CONFIG_KEY_0: 'url.nexusgit::project.insteadOf', GIT_CONFIG_VALUE_0: 'git@github.com:o/r.git',
            NEXUS_PROJECT_GIT_SOCKET_DIR: '/d'});
    assert.throws(() => gitGrantEnv({GIT_CONFIG_COUNT: 'x'}, ['a'], false, '/d'));
});

void test('a route is the launcher\'s whole object or refused', () => {
    assert.deepEqual(gitRoute(JSON.stringify(kRoute)),
        {host: kMas, user: 'git', port: 22, hostKey: kMas, alias: 'git-mas-rowan', repository: 'mas-bandwidth/rowan'});
    const changes: Record<string, unknown>[] = [{host: 'github.com'}, {host: '-oProxyCommand=id'}, {host: 'Git-Mas.example'},
        {host: 'a..b'}, {host: ''}, {host_key: '-oProxyCommand=id'}, {host_key: ''}, {alias: '-oProxyCommand=id'},
        {alias: 'git@x'}, {alias: ''}, {user: '-l'}, {user: 'git user'}, {user: ''}, {port: 0}, {port: 65536},
        {port: '22'}, {port: true}, {port: 22.5}, {repository: 'o/../r'}, {repository: 'o'}, {repository: 7},
        {repository: 'o/r.git'}, {repository: 'o/r x'}, {key: '/Users/x/.ssh/id'}];
    for (const change of changes)
        assert.throws(() => gitRoute(JSON.stringify({...kRoute, ...change})), /Invalid git host route/u, JSON.stringify(change));
    for (const missing of Object.keys(kRoute))
        assert.throws(() => gitRoute(JSON.stringify(Object.fromEntries(Object.entries(kRoute).filter(([k]) => k !== missing)))), missing);
    for (const text of ['', '[]', 'null', '{', '"x"'])
        assert.throws(() => gitRoute(text), /Invalid git host route/u, text);
});

void test('ssh to a second host is the list\'s address, user, port and pinned key on the AI\'s own alias', () => {
    const route = gitRoute(JSON.stringify(kRoute));
    assert.deepEqual(gitRouteSshArgs(route, 'git-receive-pack'),
        ['-T', '-oBatchMode=yes', '-oStrictHostKeyChecking=yes', '-oClearAllForwardings=yes', '-oForwardAgent=no',
            '-oHostname=' + kMas, '-oHostKeyAlias=' + kMas, '-p', '22', 'git@git-mas-rowan',
            'git-receive-pack mas-bandwidth/rowan.git']);
    for (const part of gitRouteSshArgs(route, 'git-upload-pack')) assert.ok(!part.includes('github'), part);
    const alt = gitRoute(JSON.stringify({host: 'git.alt.example', user: 'forge', port: 2222, host_key: 'git-alt', alias: 'alt-rowan', repository: 'team/tool.kit'}));
    assert.deepEqual(gitRouteSshArgs(alt, 'git-upload-pack').slice(5),
        ['-oHostname=git.alt.example', '-oHostKeyAlias=git-alt', '-p', '2222', 'forge@alt-rowan', 'git-upload-pack team/tool.kit.git']);
});

void test('only the home\'s own URLs on the second host are rewritten, each spelling whole', () => {
    const route = gitRoute(JSON.stringify(kRoute));
    const sources = gitRouteSources(route);
    for (const url of ['git@' + kMas + ':mas-bandwidth/rowan.git', 'git@' + kMas + ':mas-bandwidth/rowan',
        'ssh://git@' + kMas + '/mas-bandwidth/rowan.git', 'ssh://git@' + kMas + '/mas-bandwidth/rowan',
        kMas + ':mas-bandwidth/rowan.git', 'ssh://' + kMas + '/mas-bandwidth/rowan',
        'ssh://git@' + kMas + ':22/mas-bandwidth/rowan.git', 'ssh://' + kMas + ':22/mas-bandwidth/rowan'])
        assert.ok(sources.includes(url), url);
    assert.equal(sources.length, 12);
    for (const source of sources) {
        assert.ok(source.includes(kMas) && source.includes('mas-bandwidth/rowan'), source);
        assert.ok(!source.startsWith('http') && !source.includes('github'), source);
    }
    // No bare host prefix: another repository on the host is no source, so git never sends it to the grant.
    assert.ok(!sources.includes('git@' + kMas + ':') && !sources.includes('git@' + kMas + ':mas-bandwidth/'));
    const env = gitGrantEnv({GIT_CONFIG_COUNT: '1', GIT_CONFIG_KEY_0: 'core.hooksPath', GIT_CONFIG_VALUE_0: '/hooks'}, sources, false, '/d');
    assert.equal(env['GIT_CONFIG_COUNT'], '13');
    assert.equal(env['GIT_CONFIG_KEY_0'], 'core.hooksPath');
    for (let i = 1; i <= 12; ++i) {
        assert.equal(env['GIT_CONFIG_KEY_' + String(i)], 'url.nexusgit::home.insteadOf');
        assert.equal(env['GIT_CONFIG_VALUE_' + String(i)], sources[i - 1]);
    }
    assert.equal(env['NEXUS_GIT_SOCKET_DIR'], '/d');
    // Another user and port are the route's own.
    const alt = gitRoute(JSON.stringify({host: 'git.alt.example', user: 'forge', port: 2222, host_key: 'git-alt', alias: 'alt-rowan', repository: 'team/tool.kit'}));
    assert.ok(gitRouteSources(alt).includes('ssh://forge@git.alt.example:2222/team/tool.kit.git'));
    assert.ok(!gitRouteSources(alt).some(source => source.startsWith('git@')));
});

void test('--git-host is a workspace grant: with the wall, never without it', () => {
    const base = ['--account', 'a', '--cwd', '/w'];
    const walled = parseArguments([...base, '--limit', 'cwd', '--git-host', JSON.stringify(kRoute)]);
    assert.ok(!('error' in walled));
    assert.deepEqual(walled.gitHosts, [JSON.stringify(kRoute)]);
    // Once per route: the home's and the extra routes, in the launcher's order.
    const both = parseArguments([...base, '--limit', 'cwd', '--git-host', JSON.stringify(kRoute), '--git-host', JSON.stringify(kExtra)]);
    assert.ok(!('error' in both));
    assert.deepEqual(both.gitHosts, [JSON.stringify(kRoute), JSON.stringify(kExtra)]);
    // A set that does not read stops the driver, never a grant broader than the launcher gave.
    assert.ok('error' in parseArguments([...base, '--limit', 'cwd', '--git-host', JSON.stringify({...kExtra, repositories: ['*/*']})]));
    assert.ok('error' in parseArguments([...base, '--limit', 'cwd', '--git-host', JSON.stringify(kRoute), '--git-host', JSON.stringify(kRoute)]));
    assert.ok('error' in parseArguments([...base, '--git-host', JSON.stringify(kExtra)]));
    assert.ok('error' in parseArguments([...base, '--git-host', JSON.stringify(kRoute)]));
    assert.ok('error' in parseArguments([...base, '--no-sandbox', '--git-host', JSON.stringify(kRoute)]));
});

/** A connection's socket in memory: what the driver wrote to the AI's git, and whether it ended. */
function fakeSocket(): {socket: Duplex; written: () => Buffer; ended: Promise<void>} {
    const chunks: Buffer[] = [];
    let finish: () => void = () => undefined;
    const ended = new Promise<void>(resolve => { finish = resolve; });
    const socket = new Duplex({
        read() { /* the AI's git sends nothing here */ },
        write(chunk: Buffer, _encoding, done) { chunks.push(chunk); done(); },
        final(done) { finish(); done(); },
    });
    return {socket, written: () => Buffer.concat(chunks), ended};
}

function fakeSsh(): EventEmitter & {stdin: PassThrough; stdout: PassThrough; kill: () => boolean} {
    return Object.assign(new EventEmitter(), {stdin: new PassThrough(), stdout: new PassThrough(), kill: () => true});
}

void test('an ssh that ends before any answer ends the AI\'s git with one Git error packet', async () => {
    assert.deepEqual(gitError('x'), Buffer.from('0011ERR nexus: x\n'));
    const {socket, written, ended} = fakeSocket();
    const ssh = fakeSsh();
    pipeGit(socket, ssh);
    ssh.stdout.end();
    ssh.emit('close', 255, null);
    await ended;
    assert.deepEqual(written(), gitError('the git host\'s ssh ended with exit 255 before any answer'));
});

void test('an ssh that cannot start ends the AI\'s git with one Git error packet', async () => {
    const {socket, written, ended} = fakeSocket();
    const ssh = fakeSsh();
    pipeGit(socket, ssh);
    ssh.emit('error', new Error('spawn /usr/bin/ssh ENOENT'));
    ssh.emit('close', null, null);
    await ended;
    assert.deepEqual(written(), gitError('the git host\'s ssh could not start'));
});

void test('an ssh that answered is passed through untouched, then the end', async () => {
    const {socket, written, ended} = fakeSocket();
    const ssh = fakeSsh();
    pipeGit(socket, ssh);
    ssh.stdout.end(Buffer.from('0000'));
    await new Promise(resolve => ssh.stdout.once('end', resolve));
    ssh.emit('close', 128, null);
    await ended;
    assert.deepEqual(written(), Buffer.from('0000'));
});

void test('extra routes reach exactly what the shared cases say, and refuse the rest by name', () => {
    const routes = gitRoutes(kCases.route_requests.routes);
    assert.ok(routes.home && routes.extras.length === 2);
    let reached = 0;
    let refused = 0;
    for (const ask of kCases.route_requests.asks) {
        if (ask.refused !== undefined) {
            refused++;
            assert.throws(() => gitRouteRequest(ask.asked, routes), (error: Error) => error.message.includes(ask.refused ?? '?'), ask.asked);
        } else {
            reached++;
            const {route, repository} = gitRouteRequest(ask.asked, routes);
            assert.equal(route.host, ask.host, ask.asked);
            assert.equal(repository, ask.repository, ask.asked);
            // ssh to that route's host on its alias, for exactly the repository decided.
            const args = gitRouteSshArgs(route, 'git-upload-pack', repository);
            assert.equal(args[args.length - 1], 'git-upload-pack ' + repository + '.git');
            assert.ok(args.includes('-oHostname=' + route.host));
        }
    }
    assert.ok(reached >= 8 && refused >= 30);
    // A line that names no host is not this socket's: github.com's grant is its own.
    assert.throws(() => gitRouteRequest('robotgamedevelopers/nexus', routes), /Unknown git host/u);
});

void test('a set of routes that does not read is refused whole', () => {
    for (const texts of kCases.bad_routes)
        assert.throws(() => gitRoutes(JSON.parse(texts) as string[]), /Invalid git host route/u, texts);
    // The home's route alone reads exactly as it did, and gitRoute takes no extra route.
    assert.deepEqual(gitRoutes([JSON.stringify(kRoute)]), {home: gitRoute(JSON.stringify(kRoute)), extras: []});
    assert.deepEqual(gitRoutes([]), {extras: []});
    assert.throws(() => gitRoute(JSON.stringify(kExtra)), /Invalid git host route/u);
});

void test('owner/* matches only within that owner, and a name only itself', () => {
    assert.ok(repoMatches('robotgamedevelopers/*', 'robotgamedevelopers/nexus'));
    assert.ok(repoMatches('mas-bandwidth/ideas', 'mas-bandwidth/ideas'));
    for (const [pattern, repository] of [['robotgamedevelopers/*', 'robotgamedevelopers-evil/nexus'],
        ['robotgamedevelopers/*', 'Robotgamedevelopers/nexus'], ['robotgamedevelopers/*', 'robotgamedeveloper/nexus'],
        ['robotgamedevelopers/*', 'robotgamedevelopers/a/b'], ['mas-bandwidth/ideas', 'mas-bandwidth/Ideas'],
        ['mas-bandwidth/ideas', 'mas-bandwidth/ideas-x']] as const)
        assert.ok(!repoMatches(pattern, repository), pattern + ' ' + repository);
    for (const good of ['o/r', 'o/*', 'Owner_1/r.e-p_o', 'o/r.gitx']) assert.ok(isRepoPattern(good), good);
    for (const bad of ['*/*', '*', 'o/*x', 'o/x*', 'o', 'o/', '/r', 'o/r.git', 'o/..', 'o/.', 'o/a..b', '../r', 'o/%2e', 'o%2fr',
        'o/a/b', 'o/r ', '-o/r', 'o/\u0131', '', 'o/' + 'r'.repeat(600)]) assert.ok(!isRepoPattern(bad), bad);
    for (const bad of [null, 7, ['o/r']]) assert.ok(!isRepoPattern(bad), String(bad));
});

void test('the extra routes rewrite each host\'s ssh URLs once, to name the host before the repository', () => {
    const alt = {host: 'git.alt.example', user: 'forge', port: 2222, host_key: 'git-alt', alias: 'alt-rowan', repositories: ['team/*']};
    const routes = gitRoutes([JSON.stringify(kRoute), JSON.stringify(kExtra), JSON.stringify(alt)]);
    const rewrites = gitExtraRewrites(routes.extras);
    assert.equal(rewrites.length, 12);
    for (const base of ['git@' + kMas + ':', 'ssh://git@' + kMas + '/', kMas + ':', 'ssh://' + kMas + '/',
        'ssh://git@' + kMas + ':22/', 'ssh://' + kMas + ':22/'])
        assert.ok(rewrites.some(([key, value]) => key === 'url.nexusgit::@' + kMas + '/.insteadOf' && value === base), base);
    assert.ok(rewrites.some(([key, value]) => key === 'url.nexusgit::@git.alt.example/.insteadOf' && value === 'ssh://forge@git.alt.example:2222/'));
    // Two extra routes to one host rewrite it once; the home's own URLs are the home grant's (gitRouteSources).
    assert.equal(gitExtraRewrites([...routes.extras, ...routes.extras]).length, 12);
    for (const [, value] of rewrites) assert.ok(!value.includes('github') && !value.startsWith('http'), value);
    const env = gitExtraEnv({GIT_CONFIG_COUNT: '1', GIT_CONFIG_KEY_0: 'core.hooksPath', GIT_CONFIG_VALUE_0: '/hooks'}, rewrites, '/e');
    assert.equal(env['GIT_CONFIG_COUNT'], '13');
    assert.equal(env['GIT_CONFIG_KEY_0'], 'core.hooksPath');
    assert.equal(env['GIT_CONFIG_KEY_1'], rewrites[0]?.[0]);
    assert.equal(env['NEXUS_EXTRA_GIT_SOCKET_DIR'], '/e');
    assert.throws(() => gitExtraEnv({GIT_CONFIG_COUNT: 'x'}, rewrites, '/e'));
});

void test('an extra route\'s connection is decided before any ssh: refused by one Git error packet', async () => {
    const routes = gitRoutes([JSON.stringify(kRoute), JSON.stringify(kExtra)]);
    for (const [asked, why] of [['@' + kMas + '/mas-bandwidth/other', 'Not a repository this AI\'s routes reach on that git host.'],
        ['@' + kMas + '/robotgamedevelopers-evil/nexus', 'Not a repository this AI\'s routes reach on that git host.'],
        ['@github.com/robotgamedevelopers/nexus', 'Unknown git host.'],
        ['@' + kMas + '/robotgamedevelopers/%2e%2e', 'Invalid GitHub repository.']] as const) {
        const {socket, written, ended} = fakeSocket();
        serveRouteRequest(socket, 'git-upload-pack', routes, () => { throw new Error('no ssh for a refused name'); });
        socket.push(Buffer.from(asked + '\n0000'));
        await ended;
        assert.deepEqual(written(), gitError('refused: ' + why), asked);
    }
    // A line with no end, past the longest a request may be, is refused too.
    const {socket, written, ended} = fakeSocket();
    serveRouteRequest(socket, 'git-upload-pack', routes, () => { throw new Error('no ssh'); });
    socket.push(Buffer.from('@' + kMas + '/' + 'x'.repeat(2000)));
    await ended;
    assert.deepEqual(written(), gitError('refused: Invalid GitHub repository.'));
});

void test('an extra route\'s allowed connection runs ssh for that repository and passes the rest through', async () => {
    const routes = gitRoutes([JSON.stringify(kExtra)]);
    const {socket, written, ended} = fakeSocket();
    const ssh = fakeSsh();
    let started: string[] = [];
    const sent: Buffer[] = [];
    ssh.stdin.on('data', (chunk: Buffer) => sent.push(chunk));
    serveRouteRequest(socket, 'git-receive-pack', routes, args => { started = args; return ssh; });
    socket.push(Buffer.from('@' + kMas + '/robotgamedevelopers/nexus.git\n0009want'));
    await new Promise(resolve => setImmediate(resolve));
    assert.deepEqual(started.slice(5), ['-oHostname=' + kMas, '-oHostKeyAlias=' + kMas, '-p', '22', 'git@git-mas-rowan',
        'git-receive-pack robotgamedevelopers/nexus.git']);
    assert.deepEqual(Buffer.concat(sent), Buffer.from('0009want'));
    ssh.stdout.end(Buffer.from('0000'));
    await new Promise(resolve => ssh.stdout.once('end', resolve));
    ssh.emit('close', 0, null);
    await ended;
    assert.deepEqual(written(), Buffer.from('0000'));
});

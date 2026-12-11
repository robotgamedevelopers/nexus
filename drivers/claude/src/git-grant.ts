// Two repository-scoped Git protocol streams. Only the driver starts ssh and selects its destination: github.com, or
// the one host of the server's closed list of git hosts the launcher gave it a route to (docs/policy.md "Git hosts").
import { spawn } from 'node:child_process';
import { mkdtempSync, rmSync } from 'node:fs';
import type { EventEmitter } from 'node:events';
import { createServer } from 'node:net';
import type { Duplex, Readable, Writable } from 'node:stream';

const remotePattern = /^git@([a-z0-9][a-z0-9.-]*):([a-zA-Z0-9_-]+\/[a-zA-Z0-9_.-]+\.git)$/u;

/** Where the driver keeps its sockets (the git grant's, the work routes' and the bus listener's): never /tmp or TMPDIR, which
 * every sandbox may write (docs/policy.md "The process wall"), so no AI's sandbox can remove another session's socket or
 * reach it through a grant. Each sandbox is allowed its own sockets by name (allowUnixSockets). */
export const kSocketRoot = '/private/var/tmp';

/** A second git host for this AI's home, as the launcher read it from the server's closed list (policy/nexus_policy.py
 * git_route, docs/policy.md "Git hosts"): `host` (what ssh connects to), `user`, `port`, `hostKey` (the name its key is
 * pinned under in known_hosts), `alias` (the AI's own ssh alias for the host: its key and no other) and `repository`
 * (owner/name, its home there). Never github.com, whose grant is gitGrant's own. */
export interface GitRoute { host: string; user: string; port: number; hostKey: string; alias: string; repository: string }

const hostPattern = /^[a-z0-9][a-z0-9.-]{0,252}$/u;
const userPattern = /^[a-z_][a-z0-9_-]{0,31}$/u;
const repositoryPattern = /^[A-Za-z0-9][A-Za-z0-9_-]*\/[A-Za-z0-9_.-]+$/u;
const routeFields = ['alias', 'host', 'host_key', 'port', 'repository', 'user'];

/** The launcher's --git-host value, a JSON object of exactly routeFields, as a GitRoute; throws on anything else. */
export function gitRoute(text: string): GitRoute {
    const invalid = new Error('Invalid git host route');
    let parsed: unknown;
    try { parsed = JSON.parse(text); } catch { throw invalid; }
    if (typeof parsed !== 'object' || parsed === null || Array.isArray(parsed)) throw invalid;
    const fields = parsed as Record<string, unknown>;
    if (Object.keys(fields).sort().join(',') !== routeFields.join(',')) throw invalid;
    const {alias, host, host_key: hostKey, port, repository, user} = fields;
    for (const name of [alias, host, hostKey])
        if (typeof name !== 'string' || !hostPattern.test(name) || name.includes('..')) throw invalid;
    if (host === 'github.com' || typeof user !== 'string' || !userPattern.test(user) || typeof port !== 'number' ||
        !Number.isInteger(port) || port < 1 || port > 65535 || typeof repository !== 'string' ||
        !repositoryPattern.test(repository) || repository.includes('..') || repository.endsWith('.git')) throw invalid;
    return {host: host as string, user, port, hostKey: hostKey as string, alias: alias as string, repository};
}

/** A github.com grant's remote, `git@<alias>:<owner>/<repo>.git`, taken apart; undefined when it is anything else. */
export function gitHubRemote(remote: string): {alias: string; repo: string} | undefined {
    const match = remotePattern.exec(remote);
    const alias = match?.[1];
    const repo = match?.[2];
    if (!alias || !repo || repo.includes('..') || alias.includes('..')) return undefined;
    return {alias, repo};
}

/** The ssh arguments for one connection of a github.com grant: only github.com, only that service and repository. */
export function gitHubSshArgs(alias: string, service: string, repo: string): string[] {
    return ['-T', '-oBatchMode=yes', '-oStrictHostKeyChecking=yes',
        '-oClearAllForwardings=yes', '-oForwardAgent=no', '-oHostname=github.com', '-p', '22',
        'git@' + alias, service + ' ' + repo];
}

/** The same toward a route's host: the address, user, port and pinned key name the server's list gives, on the AI's own
 * alias for that host; only that service, only its home. */
export function gitRouteSshArgs(route: GitRoute, service: string): string[] {
    return ['-T', '-oBatchMode=yes', '-oStrictHostKeyChecking=yes',
        '-oClearAllForwardings=yes', '-oForwardAgent=no', '-oHostname=' + route.host, '-oHostKeyAlias=' + route.hostKey,
        '-p', String(route.port), route.user + '@' + route.alias, service + ' ' + route.repository + '.git'];
}

/** Every way git spells the route's one repository as an ssh URL, with and without .git: each is rewritten to the
 * grant whole, so no other repository's URL on the host matches one exactly, and one that only starts like it names no
 * socket (bin/git-remote-nexusgit refuses it). */
export function gitRouteSources(route: GitRoute): string[] {
    const at = route.user + '@' + route.host;
    const port = String(route.port);
    const bases = [at + ':', 'ssh://' + at + '/', route.host + ':', 'ssh://' + route.host + '/',
        'ssh://' + at + ':' + port + '/', 'ssh://' + route.host + ':' + port + '/'];
    return bases.flatMap(base => [base + route.repository + '.git', base + route.repository]);
}

export function gitGrant(remote: string, env: Record<string, string>, source = remote, project = false) {
    const parts = gitHubRemote(remote);
    if (process.platform !== 'darwin' || !parts) throw new Error('Invalid GitHub repository grant for this platform');
    return serveGit(service => gitHubSshArgs(parts.alias, service, parts.repo), [source], env, project);
}

/** The grant for a home on a second git host (--git-host): the same two sockets, ssh to the route's host alone. */
export function gitHostGrant(route: GitRoute, env: Record<string, string>) {
    if (process.platform !== 'darwin') throw new Error('Invalid git host grant for this platform');
    return serveGit(service => gitRouteSshArgs(route, service), gitRouteSources(route), env, false);
}

/** One Git error packet, "ERR nexus: <why>": the first thing git reads from a host, and on it git says "remote error"
 * and ends. The helper's nc passes nothing back when the driver only ends the socket, and git waits for the host's
 * first line for ever (Johnny, 2026-12-10, on #1338). `why` is the driver's own words. */
export function gitError(why: string): Buffer {
    const body = Buffer.from('ERR nexus: ' + why + '\n');
    return Buffer.concat([Buffer.from((body.length + 4).toString(16).padStart(4, '0')), body]);
}

/** What pipeGit needs of the ssh it was given: ChildProcessWithoutNullStreams, or a test's fake. */
export interface GitChild extends EventEmitter { stdin: Writable; stdout: Readable; kill(): boolean }

/** One connection of the grant: the AI's git to ssh and back. An ssh that ends, or cannot start, before it said
 * anything ends the AI's git with one Git error packet (gitError) rather than a closed socket git would wait on. */
export function pipeGit(socket: Duplex, child: GitChild): void {
    let answered = false;
    let ended = false;
    const end = (why: string) => {
        if (ended) return;
        ended = true;
        if (answered || socket.destroyed) socket.end();
        else socket.end(gitError(why));
    };
    child.stdin.on('error', () => socket.destroy());
    socket.on('error', () => child.kill());
    child.on('error', () => { end('the git host\'s ssh could not start'); });
    socket.on('close', () => child.kill());
    socket.pipe(child.stdin);
    child.stdout.on('data', () => { answered = true; });
    child.stdout.pipe(socket, {end: false});
    child.on('close', (code: number | null, signal: string | null) => {
        end('the git host\'s ssh ended with ' + (code === null ? 'signal ' + String(signal) : 'exit ' + String(code)) +
            ' before any answer');
    });
}

function serveGit(sshArgs: (service: string) => string[], sources: string[], env: Record<string, string>, project: boolean) {
    const directory = mkdtempSync(kSocketRoot + '/nexus-git-');
    const sockets: string[] = [];
    const listeners = ['git-upload-pack', 'git-receive-pack'].map(service => {
        const path = directory + '/' + service;
        sockets.push(path);
        const listener = createServer({allowHalfOpen: true}, socket => {
            pipeGit(socket, spawn('/usr/bin/ssh', sshArgs(service), {stdio: ['pipe', 'pipe', 'inherit']}));
        });
        listener.listen(path);
        listener.unref();
        return listener;
    });
    process.once('exit', () => {
        for (const listener of listeners) listener.close();
        rmSync(directory, {recursive: true, force: true});
    });
    return {sockets, env: gitGrantEnv(env, sources, project, directory)};
}

/** The environment a grant gives the AI's git: after the settings it already has, each of `sources` rewritten to the
 * grant's helper (one source for a github.com grant, as it always was), and where the helper finds the sockets. */
export function gitGrantEnv(env: Record<string, string>, sources: string[], project: boolean, directory: string): Record<string, string> {
    const i = Number(env['GIT_CONFIG_COUNT'] ?? 0);
    if (!Number.isSafeInteger(i) || i < 0) throw new Error('Invalid Git config count');
    const out: Record<string, string> = {...env, GIT_CONFIG_COUNT: String(i + sources.length)};
    sources.forEach((source, n) => {
        out['GIT_CONFIG_KEY_' + String(i + n)] = 'url.nexusgit::' + (project ? 'project' : 'home') + '.insteadOf';
        out['GIT_CONFIG_VALUE_' + String(i + n)] = source;
    });
    out[project ? "NEXUS_PROJECT_GIT_SOCKET_DIR" : "NEXUS_GIT_SOCKET_DIR"] = directory;
    return out;
}

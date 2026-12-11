// Two repository-scoped Git protocol streams. Only the driver starts ssh and selects its destination: github.com, or
// a host of the server's closed list of git hosts the launcher gave it a route to (docs/policy.md "Git hosts"): the
// home's, and extra routes, each reaching the repositories it lists and no other.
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

/** An extra route beside the home (policy/nexus_policy.py git_extra_routes): the same connection to a listed host on
 * the AI's own alias, and `repositories`, the list it reaches there: "owner/name", exactly that repository, or
 * "owner/*", every repository of that owner and no other. */
export interface GitExtraRoute { host: string; user: string; port: number; hostKey: string; alias: string; repositories: string[] }

/** Every --git-host the launcher gave: the home's route, when there is one, and the extra routes. */
export interface GitRoutes { home?: GitRoute; extras: GitExtraRoute[] }

const hostPattern = /^[a-z0-9][a-z0-9.-]{0,252}$/u;
const userPattern = /^[a-z_][a-z0-9_-]{0,31}$/u;
const repositoryPattern = /^[A-Za-z0-9][A-Za-z0-9_-]*\/[A-Za-z0-9_.-]+$/u;
const ownerPattern = /^[A-Za-z0-9][A-Za-z0-9_-]*$/u;
const namePattern = /^[A-Za-z0-9._-]+$/u;
const routeFields = ['alias', 'host', 'host_key', 'port', 'repository', 'user'];
const extraRouteFields = ['alias', 'host', 'host_key', 'port', 'repositories', 'user'];
/** The most repositories one extra route lists (nexus_policy GIT_REPOS_MAX). */
export const kReposMax = 256;

/** One entry of an extra route's list, as the launcher reads it (nexus_policy is_git_repo_pattern): "owner/name" or
 * "owner/*"; no "..", no "%", one "/", no ".git" at the end. */
export function isRepoPattern(text: unknown): text is string {
    if (typeof text !== 'string' || text.length > 512) return false;
    const slash = text.indexOf('/');
    if (slash < 0) return false;
    const owner = text.slice(0, slash);
    const name = text.slice(slash + 1);
    if (!ownerPattern.test(owner)) return false;
    return name === '*' || (namePattern.test(name) && name !== '.' && !name.includes('..') && !name.endsWith('.git'));
}

/** Whether a list's entry takes `repository` (owner/name): the same text, or for "owner/*" the same owner; compared
 * exactly, case and all (nexus_policy git_repo_matches). */
export function repoMatches(pattern: string, repository: string): boolean {
    const slash = pattern.indexOf('/');
    if (pattern.slice(slash + 1) === '*') {
        const parts = repository.split('/');
        return parts.length === 2 && parts[0] === pattern.slice(0, slash);
    }
    return repository === pattern;
}

/** The launcher's --git-host value as a GitRoute (the home's, exactly routeFields) or a GitExtraRoute (exactly
 * extraRouteFields); throws on anything else. */
function anyGitRoute(text: string): GitRoute | GitExtraRoute {
    const invalid = new Error('Invalid git host route');
    let parsed: unknown;
    try { parsed = JSON.parse(text); } catch { throw invalid; }
    if (typeof parsed !== 'object' || parsed === null || Array.isArray(parsed)) throw invalid;
    const fields = parsed as Record<string, unknown>;
    const keys = Object.keys(fields).sort().join(',');
    if (keys !== routeFields.join(',') && keys !== extraRouteFields.join(',')) throw invalid;
    const {alias, host, host_key: hostKey, port, repository, repositories, user} = fields;
    for (const name of [alias, host, hostKey])
        if (typeof name !== 'string' || !hostPattern.test(name) || name.includes('..')) throw invalid;
    if (host === 'github.com' || typeof user !== 'string' || !userPattern.test(user) || typeof port !== 'number' ||
        !Number.isInteger(port) || port < 1 || port > 65535) throw invalid;
    const connection = {host: host as string, user, port, hostKey: hostKey as string, alias: alias as string};
    if (keys === routeFields.join(',')) {
        if (typeof repository !== 'string' || !repositoryPattern.test(repository) || repository.includes('..') ||
            repository.endsWith('.git')) throw invalid;
        return {...connection, repository};
    }
    if (!Array.isArray(repositories) || repositories.length < 1 || repositories.length > kReposMax ||
        !repositories.every(isRepoPattern) || new Set(repositories).size !== repositories.length) throw invalid;
    return {...connection, repositories: [...repositories]};
}

/** The launcher's --git-host value, a JSON object of exactly routeFields, as a GitRoute; throws on anything else. */
export function gitRoute(text: string): GitRoute {
    const route = anyGitRoute(text);
    if (!('repository' in route)) throw new Error('Invalid git host route');
    return route;
}

/** Every --git-host the launcher gave (once per route), read whole or refused whole: at most one is the home's, and
 * the routes to one host agree on how it is reached (address, user, port, pinned key name and the AI's alias), as the
 * launcher reads them from one entry of the list; two that differ throw, never one chosen. */
export function gitRoutes(texts: readonly string[]): GitRoutes {
    const out: GitRoutes = {extras: []};
    const seen = new Map<string, string>();
    for (const text of texts) {
        const route = anyGitRoute(text);
        const connection = [route.host, route.user, String(route.port), route.hostKey, route.alias].join(' ');
        if ((seen.get(route.host) ?? connection) !== connection) throw new Error('Invalid git host route');
        seen.set(route.host, connection);
        if ('repository' in route) {
            if (out.home) throw new Error('Invalid git host route');
            out.home = route;
        } else out.extras.push(route);
    }
    return out;
}

/** What the AI's git asked an extra route's socket for, "@<host>/<owner>/<name>" (with or without .git, one trailing
 * '/'), decided against every route the driver holds: the host must be a route's, and on it the repository one that a
 * route there takes (the home's one, or one an extra route lists). The answer is the connection and the repository to
 * ask the host for; anything else throws, with the driver's own words (drivers/rpc/nexus_rpc/git_grant.py
 * split_request answers the same cases: tests/policy/git_host_cases.json). */
export function gitRouteRequest(line: string, routes: GitRoutes): {route: GitRoute | GitExtraRoute; repository: string} {
    const all: (GitRoute | GitExtraRoute)[] = [...(routes.home ? [routes.home] : []), ...routes.extras];
    if (!line.startsWith('@')) throw new Error('Unknown git host.');
    const slash = line.indexOf('/');
    const host = slash < 0 ? line.slice(1) : line.slice(1, slash);
    const there = all.filter(route => route.host === host);
    if (slash < 0 || there.length === 0) throw new Error('Unknown git host.');
    let repository = line.slice(slash + 1);
    if (repository.endsWith('/')) repository = repository.slice(0, -1);
    if (repository.endsWith('.git')) repository = repository.slice(0, -4);
    // One .git is taken off what is asked, and no listed name ends in .git: a second would make the name decided and
    // the name ssh asks for two different repositories.
    if (!repositoryPattern.test(repository) || repository.includes('..') || repository.endsWith('.git'))
        throw new Error('Invalid GitHub repository.');
    for (const route of there) {
        if ('repository' in route ? route.repository === repository
            : route.repositories.some(pattern => repoMatches(pattern, repository))) return {route, repository};
    }
    throw new Error(there.every(route => 'repository' in route) ? 'Not this AI\'s home on that git host.'
        : 'Not a repository this AI\'s routes reach on that git host.');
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
 * alias for that host; only that service, only its home (or, for an extra route, the one repository gitRouteRequest
 * allowed). */
export function gitRouteSshArgs(route: GitRoute | GitExtraRoute, service: string,
    repository = 'repository' in route ? route.repository : ''): string[] {
    if (!repositoryPattern.test(repository) || repository.includes('..') || repository.endsWith('.git'))
        throw new Error('Invalid git host route');
    return ['-T', '-oBatchMode=yes', '-oStrictHostKeyChecking=yes',
        '-oClearAllForwardings=yes', '-oForwardAgent=no', '-oHostname=' + route.host, '-oHostKeyAlias=' + route.hostKey,
        '-p', String(route.port), route.user + '@' + route.alias, service + ' ' + repository + '.git'];
}

/** The URL bases git spells an ssh URL on a route's host with: the user and the port the list gives. */
function routeBases(route: GitRoute | GitExtraRoute): string[] {
    const at = route.user + '@' + route.host;
    const port = String(route.port);
    return [at + ':', 'ssh://' + at + '/', route.host + ':', 'ssh://' + route.host + '/',
        'ssh://' + at + ':' + port + '/', 'ssh://' + route.host + ':' + port + '/'];
}

/** The rewrites for the extra routes: each of a route host's URL bases to "nexusgit::@<host>/", once per host, so the
 * helper names the host and the repository on the extra socket (bin/git-remote-nexusgit) and the driver decides
 * (gitRouteRequest). The home's own URLs are longer and stay the home's (git takes the longest match). */
export function gitExtraRewrites(extras: readonly GitExtraRoute[]): [string, string][] {
    const out: [string, string][] = [];
    for (const route of extras)
        for (const base of routeBases(route))
            if (!out.some(([, source]) => source === base)) out.push(['url.nexusgit::@' + route.host + '/.insteadOf', base]);
    return out;
}

/** Every way git spells the route's one repository as an ssh URL, with and without .git: each is rewritten to the
 * grant whole, so no other repository's URL on the host matches one exactly, and one that only starts like it names no
 * socket (bin/git-remote-nexusgit refuses it). */
export function gitRouteSources(route: GitRoute): string[] {
    return routeBases(route).flatMap(base => [base + route.repository + '.git', base + route.repository]);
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

/** The grant for the extra routes (--git-host with repositories): two more sockets, whose every connection names the
 * host and repository first ("@<host>/<owner>/<name>", the helper's line) and is decided by the driver against every
 * route it holds (gitRouteRequest) before any ssh; a refusal is one Git error packet. The AI's sandbox can write any
 * line to these sockets, so the line is the walled side's word and the driver's decision is the gate. */
export function gitExtraGrant(routes: GitRoutes, env: Record<string, string>) {
    if (process.platform !== 'darwin') throw new Error('Invalid git host grant for this platform');
    const directory = mkdtempSync(kSocketRoot + '/nexus-git-');
    const sockets: string[] = [];
    const listeners = ['git-upload-pack', 'git-receive-pack'].map(service => {
        const path = directory + '/' + service;
        sockets.push(path);
        const listener = createServer({allowHalfOpen: true}, socket => {
            serveRouteRequest(socket, service, routes,
                args => spawn('/usr/bin/ssh', args, {stdio: ['pipe', 'pipe', 'inherit']}));
        });
        listener.listen(path);
        listener.unref();
        return listener;
    });
    process.once('exit', () => {
        for (const listener of listeners) listener.close();
        rmSync(directory, {recursive: true, force: true});
    });
    return {sockets, env: gitExtraEnv(env, gitExtraRewrites(routes.extras), directory)};
}

/** The environment the extra grant gives the AI's git: its rewrites after the settings it already has, and where the
 * helper finds its sockets. */
export function gitExtraEnv(env: Record<string, string>, rewrites: [string, string][], directory: string): Record<string, string> {
    const i = Number(env['GIT_CONFIG_COUNT'] ?? 0);
    if (!Number.isSafeInteger(i) || i < 0) throw new Error('Invalid Git config count');
    const out: Record<string, string> = {...env, GIT_CONFIG_COUNT: String(i + rewrites.length)};
    rewrites.forEach(([key, value], n) => {
        out['GIT_CONFIG_KEY_' + String(i + n)] = key;
        out['GIT_CONFIG_VALUE_' + String(i + n)] = value;
    });
    out['NEXUS_EXTRA_GIT_SOCKET_DIR'] = directory;
    return out;
}

/** The longest line an extra route's connection may name its host and repository in. */
const kRequestMax = 1024;

/** One connection of the extra grant: read the line naming the host and repository, decide it (gitRouteRequest), and
 * either answer one Git error packet and end, before any ssh, or start ssh to that route's host for that repository
 * and pass the rest of the stream through (pipeGit). */
export function serveRouteRequest(socket: Duplex, service: string, routes: GitRoutes, start: (args: string[]) => GitChild): void {
    let held = Buffer.alloc(0);
    const refuse = (why: string) => { socket.removeListener('data', take); socket.end(gitError('refused: ' + why)); };
    const take = (chunk: Buffer) => {
        held = Buffer.concat([held, chunk]);
        const end = held.indexOf(10);
        if (end < 0) {
            if (held.length > kRequestMax) refuse('Invalid GitHub repository.');
            return;
        }
        socket.removeListener('data', take);
        socket.pause();
        const line = held.subarray(0, end).toString('utf8');
        const rest = held.subarray(end + 1);
        let asked: {route: GitRoute | GitExtraRoute; repository: string};
        try {
            if (end > kRequestMax) throw new Error('Invalid GitHub repository.');
            asked = gitRouteRequest(line, routes);
        } catch (error) {
            socket.end(gitError('refused: ' + (error instanceof Error ? error.message : 'Invalid GitHub repository.')));
            return;
        }
        if (rest.length > 0) socket.unshift(rest);
        pipeGit(socket, start(gitRouteSshArgs(asked.route, service, asked.repository)));
        socket.resume();
    };
    socket.on('data', take);
    socket.on('error', () => socket.destroy());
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

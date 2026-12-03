// The environment the harness runs in: the server's, without anything that would make Claude bill an API key or
// another provider, or use a login other than the account's (account.ts), which is then added. Pure.

import { mkdtempSync, realpathSync, rmSync } from 'node:fs';
import type { Account } from './account.js';

/**
 * Whether `name` is a variable that can put Claude on an API key, an API gateway or another provider, or that
 * belongs to a Claude Code session the driver was started from:
 *   ANTHROPIC_*            API key, auth token, base URL, custom headers, and every provider's own settings
 *   CLAUDE_CODE_USE_*      the switch to Bedrock, Vertex, Foundry and the other providers
 *   AWS_BEARER_TOKEN_BEDROCK, *_API_KEY of a provider (Bedrock, Vertex, Foundry)
 *   CLAUDECODE, CLAUDE_CODE_*  a parent Claude Code session's plumbing, and CLAUDE_CODE_OAUTH_TOKEN, a login's token
 *   CLAUDE_CONFIG_DIR      another login's directory
 * The account's own CLAUDE_CONFIG_DIR comes only from its directory under nexus's home; its token is in no environment
 * at all (wall.ts: Claude reads it from a descriptor).
 */
export function isApiKeyVariable(name: string): boolean {
    return name === 'CLAUDE_CONFIG_DIR'
        || name.startsWith('ANTHROPIC_')
        || name.startsWith('CLAUDE_CODE_')
        || name === 'CLAUDECODE'
        || name === 'AWS_BEARER_TOKEN_BEDROCK'
        || /^(VERTEX|BEDROCK|FOUNDRY|AZURE_FOUNDRY)_.*(KEY|TOKEN)/.test(name);
}

/** `env` without the API-key variables, and the names it removed (never their values). */
export function scrub(env: Readonly<Record<string, string | undefined>>): { env: Record<string, string>; removed: string[] } {
    const kept: Record<string, string> = {};
    const removed: string[] = [];
    for (const [name, value] of Object.entries(env)) {
        if (value === undefined) {
            continue;
        }
        if (isApiKeyVariable(name)) {
            removed.push(name);
        } else {
            kept[name] = value;
        }
    }
    return { env: kept, removed: removed.sort() };
}

/**
 * Claude's environment: `scrubbed` (from scrub) with the account's Claude state directory. Never the token: it goes to Claude on a
 * descriptor (wall.ts spawnWithToken), so no tool Claude runs inherits it.
 */
export function harnessEnv(scrubbed: Readonly<Record<string, string>>, account: Account): Record<string, string> {
    return { ...scrubbed, CLAUDE_CONFIG_DIR: account.configDir };
}

/**
 * Whether `name` looks like a credential of the person's or the machine's: a token, secret, password, passphrase, API
 * or access key, private key or credential of any service (GH_TOKEN, AWS_SECRET_ACCESS_KEY, HCLOUD_TOKEN and the
 * like), or the ssh agent's socket. nexus-server's environment reaches every driver; a walled AI's commands get none
 * of these (the admin, unwalled, keeps them all). Deny-leaning: a name that only looks like one goes too.
 */
export function isCredentialVariable(name: string): boolean {
    return /TOKEN|SECRET|PASSWORD|PASSWD|PASSPHRASE|API_?KEY|ACCESS_?KEY|PRIVATE_?KEY|CREDENTIAL/i.test(name)
        || name.startsWith('AWS_') || name === 'SSH_AUTH_SOCK';
}

/** `env` without the credential variables (isCredentialVariable), and the names it removed (never their values). */
export function withoutCredentials(env: Readonly<Record<string, string>>): { env: Record<string, string>; removed: string[] } {
    const kept: Record<string, string> = {};
    const removed: string[] = [];
    for (const [name, value] of Object.entries(env)) {
        if (isCredentialVariable(name)) {
            removed.push(name);
        } else {
            kept[name] = value;
        }
    }
    return { env: kept, removed: removed.sort() };
}

/**
 * `env` with the temporary and cache variables pointed into `tmp`, the AI's own temporary directory, which the wall
 * writes (owner, 2026-11-30: file access by allow-list): a tool then never reaches for a cache outside the list, as
 * Apple's python3 did writing its bytecode under HOME's Library/Caches. TMPDIR, TMPPREFIX (zsh's here-documents),
 * PYTHONPYCACHEPREFIX and XDG_CACHE_HOME always; Go's and npm's caches only where none is set.
 *
 * CLAUDE_CODE_TMPDIR is `claudeTmp` (claudeTmpDir below), Claude's own: it makes its per-session directory there (each
 * command's output file, the shell's working-directory file), and gives the shell that as TMPDIR, the one a command
 * sees. Claude uses it only while `<it>/claude-<uid>` fits its socket-path limit (44 bytes), and otherwise falls back
 * to /tmp/claude-<uid>, which every session of the login shares and the wall neither reads nor writes: there a walled
 * AI's cat could not fstat its stdout and cc could not make a temporary file (mini-m5, nightly 47096329650).
 */
export function cacheEnv(env: Readonly<Record<string, string>>, tmp: string, claudeTmp: string = tmp): Record<string, string> {
    const out: Record<string, string> = {
        ...env, TMPDIR: tmp, TMPPREFIX: `${tmp}/zsh`, PYTHONPYCACHEPREFIX: `${tmp}/pycache`, XDG_CACHE_HOME: `${tmp}/cache`,
        CLAUDE_CODE_TMPDIR: claudeTmp,
    };
    out['GOCACHE'] ??= `${tmp}/go-build`;
    if (out['npm_config_cache'] === undefined && out['NPM_CONFIG_CACHE'] === undefined) out['npm_config_cache'] = `${tmp}/npm`;
    return out;
}

/** The longest `<CLAUDE_CODE_TMPDIR>/claude-<uid>` the pinned Claude uses (its socket-path limit), in bytes. */
export const kClaudeTmpLimit = 44;
/** Where the driver makes Claude's own temporary directory (main.ts claudeTmpDir): /tmp, short, with mkdtemp's 0700. */
export const kClaudeTmpPrefix = '/tmp/nx-';

/** Whether Claude uses `dir` as CLAUDE_CODE_TMPDIR for user `uid`, rather than falling back to /tmp/claude-<uid>. */
export function claudeTmpFits(dir: string, uid: number): boolean {
    return Buffer.byteLength(`${dir}/claude-${String(uid)}`) <= kClaudeTmpLimit;
}

/**
 * Make Claude's own temporary directory (kClaudeTmpPrefix, mkdtemp's 0700) and name it as the file system resolves it.
 * On macOS /tmp is a link to /private/tmp, and a walled shell reads nothing but what allowRead names: going through the
 * link takes a read of /tmp itself, which the wall denies (mini-m5, 2026-12-03: "deny(1) file-read-metadata /tmp"),
 * so a command could not reach its own directory by the /tmp spelling. Resolved, it never touches the link. Throws,
 * leaving nothing behind, when the resolved name is too long for Claude to use (claudeTmpFits).
 */
export function makeClaudeTmp(uid: number, mkdtemp: (prefix: string) => string = mkdtempSync,
    realpath: (p: string) => string = realpathSync, remove: (p: string) => void = (p) => { rmSync(p, { recursive: true, force: true }); }): string {
    const made = mkdtemp(kClaudeTmpPrefix);
    let real: string;
    try {
        real = realpath(made);
    } catch (e) {
        remove(made);
        throw e;
    }
    if (!claudeTmpFits(real, uid)) {
        remove(real);
        throw new Error(`${real} is too long for Claude's temporary directory (${String(kClaudeTmpLimit)} bytes with claude-<uid>)`);
    }
    return real;
}

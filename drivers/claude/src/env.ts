// The environment the harness runs in: the server's, without anything that would make Claude bill an API key or
// another provider, or use a login other than the account's (account.ts), which is then added. Pure.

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
 */
export function cacheEnv(env: Readonly<Record<string, string>>, tmp: string): Record<string, string> {
    const out: Record<string, string> = {
        ...env, TMPDIR: tmp, TMPPREFIX: `${tmp}/zsh`, PYTHONPYCACHEPREFIX: `${tmp}/pycache`, XDG_CACHE_HOME: `${tmp}/cache`,
    };
    out['GOCACHE'] ??= `${tmp}/go-build`;
    if (out['npm_config_cache'] === undefined && out['NPM_CONFIG_CACHE'] === undefined) out['npm_config_cache'] = `${tmp}/npm`;
    return out;
}

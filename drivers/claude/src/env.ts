// The environment the harness runs in: the server's, without anything that would make Claude bill an API key or
// another provider, or use a login other than the account's (account.ts), which is then added. Pure.

import { lstatSync, mkdirSync, realpathSync } from 'node:fs';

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
        || name === 'SSH_AUTH_SOCK'
        || name === 'SSH_AGENT_PID'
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
 * No credential helper and no prompt for an AI's git, whatever the person's config names (docs/security.md, "No keychain
 * for an AI's git"): the person's global config on a Mac names credential.helper=osxkeychain, and an AI's git asking it
 * for a credential put a keychain dialog on his screen (Glenn, 2026-12-17). An empty credential.helper resets every
 * helper the config files named; the GIT_CONFIG_COUNT pairs are read after them all and before any `-c`. The same as
 * the launcher's nexus_policy no_keychain and the rpc driver's git_grant.no_keychain_env.
 */
export const kNoCredentialHelper = ['credential.helper', ''] as const;
export const kNoPromptEnv: Readonly<Record<string, string>> = {
    GIT_TERMINAL_PROMPT: '0', GIT_ASKPASS: '/usr/bin/false', SSH_ASKPASS: '/usr/bin/false',
};

/**
 * `env` with kNoPromptEnv and the empty credential.helper after the git settings it already gives (GIT_CONFIG_COUNT
 * and its pairs, never clobbered); no pair added when the last credential.helper among them is already the empty one
 * (the launcher's), so it is added once however many layers apply it.
 */
export function noKeychainGitEnv(env: Readonly<Record<string, string>>): Record<string, string> {
    const count = env['GIT_CONFIG_COUNT'] ?? '0';
    if (!/^[0-9]{1,4}$/.test(count)) throw new Error('Invalid Git config count');
    const first = Number(count);
    const out: Record<string, string> = { ...env, ...kNoPromptEnv };
    let last: string | undefined;
    for (let n = 0; n < first; n++) {
        if (env[`GIT_CONFIG_KEY_${String(n)}`] === kNoCredentialHelper[0]) last = env[`GIT_CONFIG_VALUE_${String(n)}`];
    }
    if (last === kNoCredentialHelper[1]) return out;
    out[`GIT_CONFIG_KEY_${String(first)}`] = kNoCredentialHelper[0];
    out[`GIT_CONFIG_VALUE_${String(first)}`] = kNoCredentialHelper[1];
    out['GIT_CONFIG_COUNT'] = String(first + 1);
    return out;
}

/**
 * Whether `name` looks like a credential of the person's or the machine's: a token, secret, password, passphrase, API
 * or access key, private key or credential of any service (GH_TOKEN, AWS_SECRET_ACCESS_KEY, HCLOUD_TOKEN and the
 * like), or the ssh agent's socket. nexus-server's environment reaches every driver; a walled AI's commands get none
 * of these (the admin, unwalled, keeps them all). Deny-leaning: a name that only looks like one goes too.
 */
export function isCredentialVariable(name: string): boolean {
    return /TOKEN|SECRET|PASSWORD|PASSWD|PASSPHRASE|API_?KEY|ACCESS_?KEY|PRIVATE_?KEY|CREDENTIAL/i.test(name)
        || name.startsWith('AWS_') || name === 'SSH_AUTH_SOCK' || name === 'SSH_AGENT_PID';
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
 * PYTHONPYCACHEPREFIX and XDG_CACHE_HOME always; Go's and npm's caches only where none is set. CLAUDE_CODE_TMPDIR at
 * the AI's own short directory (claudeTmpOf the TMPDIR the driver was given, or `tmp`).
 */
export function cacheEnv(env: Readonly<Record<string, string>>, tmp: string): Record<string, string> {
    const out: Record<string, string> = {
        ...env, TMPDIR: tmp, CLAUDE_CODE_TMPDIR: claudeTmpOf(env['TMPDIR'] ?? tmp), TMPPREFIX: `${tmp}/zsh`, PYTHONPYCACHEPREFIX: `${tmp}/pycache`,
        XDG_CACHE_HOME: `${tmp}/cache`,
    };
    out['GOCACHE'] ??= `${tmp}/go-build`;
    if (out['npm_config_cache'] === undefined && out['NPM_CONFIG_CACHE'] === undefined) out['npm_config_cache'] = `${tmp}/npm`;
    return out;
}

/**
 * Claude's own temporary directory for a walled AI whose temporary directory is `tmp`: where Claude keeps, per login, each
 * command's working-directory file, its output and the sandbox's TMPDIR. Claude takes CLAUDE_CODE_TMPDIR only when its
 * per-login directory there (claude-<uid>) is at most 44 bytes, for its sockets; else, and with none set, it uses
 * /tmp/claude-<uid>, one directory every AI of the login shares, which the wall does not write, so every shell command
 * of a walled AI on macOS exited 1 (nightly 47096329650: the server's per-AI TMPDIR is under /var/folders). So: short
 * (/private/tmp/nx-<8 hex>/claude-<uid> is 35 bytes), in /tmp by its real path, and one per AI, named by its temporary
 * directory (FNV-1a, as the server names that one, policy::aiTemp).
 */
export function claudeTmpOf(tmp: string, tmpRoot: string = realTmp()): string {
    let h = 2166136261;
    for (const b of Buffer.from(tmp.replace(/\/+$/, ''))) h = Math.imul(h ^ b, 16777619) >>> 0;
    return `${tmpRoot}/nx-${h.toString(16).padStart(8, '0')}`;
}

/**
 * /tmp by its real path (macOS: /private/tmp). The wall reads no /tmp link (its reads are an allow-list), so a path
 * through it is refused even where the folder it names is allowed.
 */
function realTmp(): string {
    try {
        return realpathSync('/tmp');
    } catch {
        return '/tmp';
    }
}

/** Temporary directories a walled Claude session's shell uses (aiTmp, driver TMPDIR, claudeTmpOf). */
export function brokerTmps(driverTmp: string, ownTmp: string): string[] {
    return [...new Set([ownTmp, driverTmp, driverTmp ? claudeTmpOf(driverTmp) : ''].filter(Boolean))];
}

/** Makes `dir` (claudeTmpOf) private to this login, or throws: a directory, not a link, owned by it, mode 0700. */
export function makeClaudeTmp(dir: string): void {
    mkdirSync(dir, { recursive: true, mode: 0o700 });
    const st = lstatSync(dir);
    const uid = process.getuid?.();
    if (!st.isDirectory() || (uid !== undefined && st.uid !== uid) || (st.mode & 0o077) !== 0) {
        throw new Error(`${dir} is not a private directory of this login (mode ${(st.mode & 0o777).toString(8)}): Claude's temporary directory must be`);
    }
}

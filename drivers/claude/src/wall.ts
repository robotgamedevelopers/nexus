// The token wall, best effort: the AI a driver runs is kept from reading its own login. The account's token (account.ts) reaches Claude's
// process on a socket, never in an environment or an argument, and every tool Claude runs is kept out of the accounts'
// directory, which holds secrets only (Claude's own state is in harness/claude/<name>/). The layers (docs/secrets.md,
// "The token wall", which also lists what stays open; test/functional/wall.test.ts tries routes against them):
//
//   1. The token is in no environment. Claude reads it from descriptor 3, a socket the driver writes it to and closes
//      (CLAUDE_CODE_OAUTH_TOKEN_FILE_DESCRIPTOR names the number only); Claude reads to the newline, closes the
//      descriptor and unsets the name, so no tool child inherits either. The wall for the variable.
//   2. Every shell command runs in the OS sandbox (Seatbelt on macOS, bubblewrap on Linux) with no way out of it
//      (allowUnsandboxedCommands false, failIfUnavailable true): the accounts' directory can be neither read nor
//      written, and the login variables are unset. The wall for the file, against the shell and all it runs.
//   3. The sandbox's only way out to the network is the driver's proxy (egress.ts), which refuses this machine's own
//      addresses: a command does not reach its sshd, or another service of it, directly (another machine can still
//      reach it).
//   4. Read and Edit deny rules on the accounts' directory: Claude's own file tools (Read, Write, Edit, Glob, Grep,
//      NotebookEdit) refuse it, in bypassPermissions mode too. The wall for the file, against the file tools.
//   5. Nothing runs outside the sandbox but Claude itself: settings hooks are off, and no tool may write what runs
//      outside it later (configFiles: the settings and MCP files Claude loads, nexus's own files and programs, and
//      what the person's programs run on their own). The wall around 2.
//   6. A PreToolUse hook (toolRefusal) refuses a call whose command, pattern, URL or path names the directory, a path
//      that resolves into it (spellings, links and case resolved first), a file of it under another name (a hard link), a write to a
//      config file, or a URL that is not http or https. A backstop only: it reads text, and text can be spelled around.
//
// An AI limited to its directory (--limit cwd; limitOf, docs/secrets.md "A limited AI") gets, on top of these,
// the sandbox's reads and writes kept to its directory, Claude's own working-directory limit on its file tools, deny
// rules on ~/.ssh, and the hook's check that every path it opens is in its directory.
//
// Permissions stay bypassed: the sandbox allows every shell command in it without a prompt, and nothing asks.

import { execFileSync, spawn } from 'node:child_process';
import { existsSync, lstatSync, readdirSync, realpathSync, statSync } from 'node:fs';
import { tmpdir } from 'node:os';
import { fileURLToPath } from 'node:url';
import { dirname, isAbsolute, resolve } from 'node:path';

import type {
    HookCallbackMatcher, HookEvent, Options, SandboxSettings, SpawnedProcess, SpawnOptions,
} from '@anthropic-ai/claude-agent-sdk';

import { accountsDir, type Account } from './account.js';
import { claudeTmpOf } from './env.js';
import { decide, type Resolve } from './egress.js';
import { grantRoot, isOwnRealPath, kGrantRootRule } from './grant-root.js';
import { laterWorkRefusal } from './later-work.js';
import { nexusKillToolRefusal, psTable, type ProcRow } from './nexus-kill.js';
import { sshAllowList, sshIdentityToolRefusal } from './ssh-identity.js';
import { rootToolRefusal } from './roots.js';
import { kSandboxBinVariable } from './tools.js';
import { kWallFloor } from './wall-floor.js';

/**
 * Where people keep their files, by platform: the folders a limited AI's shell may not read (with HOME, wherever
 * it is). Other projects, documents, keys and other AIs' directories are under these on a usual machine; the
 * system's own folders (/usr, /etc, /opt, /Library, /System, /Applications) stay readable, so programs run.
 */
export const kDataRoots: Readonly<Record<string, readonly string[]>> = {
    darwin: ['/Users', '/Volumes', '/System/Volumes/Data/Users', '/System/Volumes/Data/Volumes'],
    linux: ['/home', '/root', '/mnt', '/media', '/run/media', '/srv'],
};

/**
 * The system's read-only roots a walled AI's shell reads, by platform: an allow-list, never the whole of /System or
 * /Library (/System/Volumes/Data is every home directory by firmlink; /Library holds the TCC database). The same list
 * as tools/sandbox darwinRoots and wall.star SYSTEM_READS, and SystemRoots in models/ProcessWall.cfg (macOS). On Linux
 * bubblewrap shows a denied folder empty or absent rather than refusing it; a platform without a row keeps the data
 * roots' deny (kDataRoots).
 */
export const kSystemReads: Readonly<Record<string, readonly string[]>> = {
    darwin: [
        '/usr', '/bin', '/sbin', '/opt/homebrew', '/opt/local',
        '/System/Library', '/System/Cryptexes', '/System/Volumes/Preboot/Cryptexes', '/System/iOSSupport', '/System/DriverKit',
        '/Library/Developer', '/Library/Frameworks', '/Library/Apple', '/Library/Java',
        '/Library/Preferences/com.apple.dt.Xcode.plist',
        '/private/etc', '/private/var/select', '/private/var/db/timezone', '/dev',
        // xcrun metal: the Metal Toolchain is a cryptex cryptexd mounts here (com.apple.MobileAsset.MetalToolchain-*)
        '/private/var/run/com.apple.security.cryptexd/mnt',
        '/etc', '/var', '/var/db/xcode_select_link', '/private/var/db/xcode_select_link',
    ],
    // Linux (owner's ask, 2026-12-03: the same shape as macOS): the programs' own roots and what they read at run time.
    // /run is its resolver only (the rest is other users' sockets and credentials); /home, /root, /mnt, /media and /srv
    // are not here, so a walk from / or ~ finds them empty at the sandbox, hook or no hook.
    linux: [
        '/usr', '/bin', '/sbin', '/lib', '/lib64', '/lib32', '/libx32', '/etc', '/opt', '/var', '/snap', '/nix',
        '/proc', '/sys', '/dev', '/run/systemd/resolve',
    ],
};

/** The active developer directory's app (Xcode.app/Contents), when it is outside the system reads: the /usr/bin shims read it. */
export function developerDirOf(realpath: (p: string) => string = realpathSync): string[] {
    try {
        const dir = realpath('/var/db/xcode_select_link').replace(/\/Developer$/, '');
        return (kSystemReads['darwin'] ?? []).some((r) => dir === r || dir.startsWith(`${r}/`)) || dir === '/' ? [] : [dir];
    } catch {
        return [];
    }
}

/**
 * Under HOME, what a limited AI's shell still reads (never writes): single named files, never a folder, that git
 * and the shell read at every start, without which `git commit` and a login shell fail. Not ~/.config/git itself: it
 * holds git's credential store. No file named as a credential store (kCredentialNames) is ever allowed. Shell start-up
 * files are readable, and people do export tokens in them: docs/secrets.md lists that as open.
 */
export const kLimitedReadsUnderHome = ['.gitconfig', '.config/git/config', '.config/git/ignore', '.config/git/attributes',
    '.profile', '.bash_profile', '.bash_login', '.bashrc', '.zshrc', '.zshenv', '.zprofile', '.zlogin', '.inputrc'] as const;

/** File names that hold a credential store (git's, and the common ones): never in a limited AI's allowed reads. */
export const kCredentialNames = ['credentials', '.git-credentials', '.netrc', '_netrc'] as const;

/**
 * Install prefixes a PATH folder's parent is allowed for, by platform: exactly these, the folder's parent only when it
 * is one of them (Linuxbrew's bin is beside its Cellar and lib). None on macOS, where a PATH folder such as
 * /Volumes/<disk>/bin would otherwise open the whole volume, or one in another user's home that home.
 */
export const kInstallPrefixes: Readonly<Record<string, readonly string[]>> = {
    darwin: [],
    linux: ['/home/linuxbrew/.linuxbrew'],
};

/** The folder Claude keeps a project's memory and transcripts in, under its state directory (its own naming). */
export function projectStateOf(configDir: string, cwd: string): string {
    return `${configDir}/projects/${cwd.replace(/[^A-Za-z0-9]/g, '-')}`;
}

/** What limits an AI to its directory: the sandbox's paths and the file tools' (wallOptions with `limited`). */
export interface Limit {
    denyRead: string[];     // the shell reads none of these, but what allowRead names in them
    allowRead: string[];    // the working directory, the session's own state, programs and the config in kLimitedReadsUnderHome
    allowWrite: string[];   // the working directory and the temporary directories only
    roots: string[];        // where the file tools may read and write: the working directory, both forms
    reads: string[];        // where else the file tools may read: the project's own memory folder, both forms
    ssh: string[];          // ~/.ssh, both forms: denied to the file tools by rule as well
}

/**
 * The limit for a session working in `cwd` with HOME `home` and Claude's state in `configDir`, on `platform`. The
 * shell reads none of HOME and the platform's data roots (kDataRoots) but the working directory, the parts of its own
 * Claude state the shell uses (its shell snapshots and session environment, and the project's memory folder), the
 * `programs` nexus runs (node, and its prefix only when that is not a denied root or a folder directly in one; the
 * driver; the sandbox's tools; each PATH folder under a denied root as that folder only, and its parent only when the
 * parent is one of kInstallPrefixes) and the files of kLimitedReadsUnderHome; it writes only the working directory and
 * the temporary directories. Nothing allowed is ~/.ssh, ~/.nexus, a folder above either, or a file named as a
 * credential store (deny-leaning: a path that is, is dropped). `cwd` is the working directory as resolved once by the
 * caller (run.ts prepare), the same path limitRefusal checked and Claude works in: it is not resolved again.
 * `keepsOut` are more denied roots, beside kDataRoots: the server's ais.json "limit_keeps_out", given as
 * `--keep-out <dir>` (a machine whose people keep files elsewhere: a second volume, a network mount, a WSL2 automount
 * root moved off /mnt). They only ever add denied roots; nexus reads none from the environment.
 */
export function limitOf(home: string, cwd: string, configDir: string, programs: readonly string[], platform: string,
    env: Readonly<Record<string, string | undefined>>, execPath: string,
    realpath: (p: string) => string = realpathSync, exists: (p: string) => boolean = existsSync,
    keepsOut: readonly string[] = [], ownTmps?: readonly string[]): Limit {
    // A data root that is not there holds nothing to read, and only root can make one: left out, since on Linux the
    // sandbox holds a denied path that does not exist open in a way that fails a shell reading it (kClaudeSandboxProtects).
    const extra = keepsOut.filter((r) => isAbsolute(r) && r !== '/');
    const roots = [...[...(kDataRoots[platform] ?? []), ...extra].filter(exists), home];
    const under = (p: string, r: string): boolean => p === r || p.startsWith(`${r}/`);
    const denied = (p: string): boolean => roots.some((r) => under(p, r));
    const guarded = [`${home}/.ssh`, `${home}/.nexus`];
    const credential = (p: string): boolean => (kCredentialNames as readonly string[]).includes(p.slice(p.lastIndexOf('/') + 1));
    const safe = (p: string): boolean => !guarded.some((g) => under(g, p) || under(p, g)) && p !== '/' && !credential(p);
    // A denied root itself, or a folder directly in one (a volume, a user's home): never opened whole as a prefix.
    const wide = (p: string): boolean => roots.some((r) => p === r || dirname(p) === r);
    const project = [projectStateOf(configDir, cwd)];
    const state = [`${configDir}/shell-snapshots`, `${configDir}/session-env`, ...project];
    const tools: string[] = [...programs];
    const nodeBin = dirname(execPath);
    if (nodeBin.endsWith('/bin') && !wide(dirname(nodeBin))) {
        tools.push(dirname(nodeBin));
    }
    const prefixes = kInstallPrefixes[platform] ?? [];
    for (const d of (env['PATH'] ?? '').split(':')) {
        if (!isAbsolute(d) || !denied(d)) {
            continue;
        }
        tools.push(d);
        const parent = dirname(d);
        if (prefixes.includes(parent)) {
            tools.push(parent);
        }
    }
    const both = (ps: readonly string[]): string[] => [...new Set(ps.flatMap((p) => bothForms(p, realpath)))];
    // Its own temporary directory only (the server's per-AI TMPDIR, policy::aiTemp): never /tmp, /private/tmp or the
    // login's whole temporary directory, where other AIs' and the person's files are (owner's sweep, 2026-11-30).
    // And Claude's own, short one (env.ts claudeTmpOf): the sandbox's TMPDIR and each command's output and directory files.
    // With none named, none is written: never os.tmpdir(), which is the server's own (the login's whole temporary
    // directory) or /tmp. wallOptions refuses such a start before it comes to this.
    // `ownTmps`, when the caller gives them, are those directories as its check found them (wallOptions,
    // grant-root.ts), taken as they are and never resolved again here.
    const own = env['TMPDIR'] ?? '';
    const tmps = ownTmps !== undefined ? [...ownTmps]
        : both([own, ...(own === '' ? [] : [claudeTmpOf(own)])].filter((t) => t !== ''));
    // On macOS and Linux reads are an allow-list (owner, 2026-11-30: "file access only by whitelist, not blacklist"): the shell
    // reads nothing under / but what allowRead names, which takes precedence over the deny. So a walk from / or ~
    // (find /, ls -R ~) is denied by the sandbox at /Users, /Volumes, /Library and /System, before macOS's privacy
    // check is asked, and never puts up a prompt. Every PATH folder is read as that folder only.
    const allowList = kSystemReads[platform];
    if (allowList !== undefined) {
        for (const d of (env['PATH'] ?? '').split(':')) {
            if (isAbsolute(d) && d !== '/' && !wide(d) && !tools.includes(d)) tools.push(d);
        }
    }
    const xcode = allowList === undefined ? [] : developerDirOf(realpath);
    // On Linux bubblewrap mounts the deeper path last, so HOME and the data roots stay denied even where an allowed
    // system root holds them (a HOME under /var, a --keep-out root under /opt), and the allowed folders inside them
    // (its directory, its programs) are mounted back over the deny.
    return {
        denyRead: allowList === undefined ? both(roots) : platform === 'darwin' ? ['/'] : ['/', ...both(roots)],
        allowRead: [cwd, ...both([...tools.filter(safe), ...kLimitedReadsUnderHome.map((f) => `${home}/${f}`)]).filter(safe)]
            .concat(both(state), allowList === undefined ? [] : [...allowList, ...xcode, ...tmps]),
        // The session's temporary directory (TMPDIR, Claude's own and its commands') and /tmp, but never one that holds
        // HOME (deny-leaning: a test's HOME made in /tmp keeps the shell from /tmp).
        allowWrite: [cwd].concat(tmps.filter((t) => !both([home]).some((h) => under(h, t)))),
        roots: [cwd],
        reads: both(project),
        ssh: both([`${home}/.ssh`]),
    };
}

/**
 * Why a limited AI cannot start in `cwd` with HOME `home`, or undefined when it can: a directory that is HOME, the
 * root, above ~/.nexus (where the logins and every session's state are) or in ~/.nexus or ~/.ssh would give the AI
 * what the limit keeps from it. `cwd` as resolved once by the caller (run.ts prepare), the path limitOf is given and
 * Claude works in; `home` as the file system resolves it.
 */
export function limitRefusal(cwd: string, home: string, realpath: (p: string) => string = realpathSync): string | undefined {
    const real = (p: string): string => {
        try {
            return realpath(p);
        } catch {
            return p;
        }
    };
    const c = cwd.replace(/\/+$/, '') || '/';
    const h = real(home).replace(/\/+$/, '');
    const under = (p: string, r: string): boolean => p === r || r === '/' || p.startsWith(`${r}/`);
    if (c === '/') {
        return `${cwd} is the root of the file system`;
    }
    if (c === h) {
        return `${cwd} is the home directory`;
    }
    if (under(`${h}/.nexus`, c)) {
        return `${cwd} holds ~/.nexus, where the logins and every session's state are`;
    }
    if (under(c, `${h}/.nexus`) || under(c, `${h}/.ssh`)) {
        return `${cwd} is inside ${under(c, `${h}/.ssh`) ? '~/.ssh' : '~/.nexus'}`;
    }
    return undefined;
}

/**
 * The process wall the server named for this driver (NEXUS_WALL_READ and NEXUS_WALL_WRITE, colon-joined; the server
 * policy's process_wall): its directories that exist and are not the root, HOME or above it, each by its real path,
 * those under no system root only (a system root is read already). Undefined when the server named none. Glenn,
 * 2026-11-30: "by default it accesses the one work directory where the AIs are under, and tmp dirs and that's it".
 *
 * `checked`, when given, holds each directory of NEXUS_WALL_WRITE as its check found it (wallOptions, grant-root.ts:
 * the name to its real path), made before this is called: a written directory is then granted only as that check
 * found it, one not in it (nothing was there) not at all, and a read directory the check found is read as found.
 * None of them is resolved again here.
 */
export function processWallDirs(env: Readonly<Record<string, string | undefined>>, home: string, cwd: string,
    realpath: (p: string) => string = realpathSync, isDir: (p: string) => boolean = (p) => {
        try { return statSync(p).isDirectory(); } catch { return false; }
    }, checked?: ReadonlyMap<string, string>): {read: string[], write: string[]} | undefined {
    const read = env['NEXUS_WALL_READ'], write = env['NEXUS_WALL_WRITE'];
    if (read === undefined || write === undefined) return undefined;
    const h = (() => { try { return realpath(home); } catch { return home; } })();
    const system = ['/usr', '/bin', '/sbin', '/System', '/Library', '/Applications', '/opt', '/private/etc', '/etc'];
    // Each name looked at once, and what that look found is what is granted, and what the floor is checked against:
    // a name that leads onto the floor (kWallFloor under HOME, as given and as resolved) through a link is left out.
    // One the server names on the floor as itself (its own build, which every wall reads) is its to name.
    const fold = (p: string): string => (process.platform === 'darwin' ? p.toLowerCase() : p);
    const homes = [...new Set([home.replace(/\/+$/, ''), h])];
    const onFloor = (p: string): boolean => homes.some((hh) => kWallFloor.some((store) =>
        within(fold(p), fold(`${hh}/${store}`)) || within(fold(`${hh}/${store}`), fold(p))));
    const found = (p: string, written: boolean): string | undefined => {
        const known = checked?.get(p.replace(/\/+$/, '') || '/');
        if (known !== undefined || (written && checked !== undefined)) return known;
        let real: string;
        try {
            real = realpath(p);
        } catch {
            return undefined;
        }
        const named = p.replace(/\/+$/, '') || '/';
        if (onFloor(real) && !isOwnRealPath(named, real, process.platform)) return undefined;
        return isDir(real) ? real : undefined;
    };
    const dirs = (list: string, written: boolean): string[] => [...new Set(list.split(':').filter((p) => isAbsolute(p))
        .map((p) => found(p, written)).filter((p) => p !== undefined))]
        .filter((p) => p !== '/' && !within(h, p) && !system.some((s) => within(p, s)) && p !== cwd);
    const w = dirs(write, true);
    return {write: w, read: dirs(read, false).filter((p) => !w.includes(p))};
}

/** The host's nova-reserve ledger (nova-reserve's default --dir), which `nova-reserve run` and `status` write. */
export const kNovaReserveDir = '/var/tmp/nova-reserve';

/**
 * The nova-reserve ledger by its real path, for a shell's one write outside its own directories: a test or a Makefile
 * in the AI's directory takes a slot on the host with `nova-reserve run` (policy/nova_steer.py lets run and status
 * through), counted with every other build on the machine and walled as the shell is. Its parent resolved (macOS:
 * /var is /private/var), the directory itself never: a link there is not granted, nor anything not a directory, and
 * when there is no ledger there is no grant (nova-reserve makes it on the host, outside any wall).
 */
export function novaReserveDir(lstat: (p: string) => { isDirectory(): boolean; isSymbolicLink(): boolean } = lstatSync,
    realpath: (p: string) => string = realpathSync, path: string = kNovaReserveDir): string | undefined {
    try {
        const real = `${realpath(dirname(path))}/${path.slice(path.lastIndexOf('/') + 1)}`;
        const info = lstat(real);
        return info.isDirectory() && !info.isSymbolicLink() ? real : undefined;
    } catch {
        return undefined;
    }
}

/**
 * Why an AI's configured directory (ais.json writable_dirs or readable_dirs, --write-dir or --read-dir) is not granted,
 * or undefined: the launcher checked its name (policy/ai_identity.py directory_refusal), and the driver checks again on
 * the same rules before it grants one. Its own real path (realpath(3), which on macOS gives each component's case on
 * disk), so no link in it makes the wall grant the link's target; off the floor (kWallFloor, policy/wall_floor.txt);
 * strictly inside no directory an AI writes (NEXUS_AI_WRITERS, the list the server and the launcher hand on), whose
 * writer could put a link in its place. On macOS, whose file systems ignore case by default, compared in one case.
 */
export function configuredDirRefusal(dir: string, home: string, env: Readonly<Record<string, string | undefined>>,
    realpath: (p: string) => string = realpathSync.native, platform: string = process.platform): string | undefined {
    const found = configuredDir(dir, home, env, realpath, platform);
    return 'why' in found ? found.why : undefined;
}

/**
 * The configured directory `dir` as configuredDirRefusal's check found it: `real`, the one path the wall grants (its
 * name, which that check found to be its own real path), never the name resolved again; or `why` it is refused.
 */
export function configuredDir(dir: string, home: string, env: Readonly<Record<string, string | undefined>>,
    realpath: (p: string) => string = realpathSync.native, platform: string = process.platform):
    { real: string } | { why: string } {
    const fold = (p: string): string => (platform === 'darwin' ? p.toLowerCase() : p);
    const under = (p: string, r: string): boolean => fold(p) === fold(r) || r === '/' || fold(p).startsWith(`${fold(r)}/`);
    const named = dir.replace(/\/+$/, '') || '/';
    let real: string;
    try {
        real = realpath(named);
    } catch {
        return { why: 'is not an existing directory' };
    }
    if (real !== named) {
        return { why: `is not its own real path (it is ${real}): name the directory itself, with no link in it, in ais.json` };
    }
    const homes = new Set([home.replace(/\/+$/, '')]);
    try { homes.add(realpath(home)); } catch { /* not there: as given */ }
    for (const h of homes) {
        if (under(h, real)) return { why: 'is the home directory or holds it' };
        for (const store of kWallFloor) {
            if (under(real, `${h}/${store}`) || under(`${h}/${store}`, real)) {
                return { why: `is, holds or is inside ~/${store}, which no AI's wall reaches` };
            }
        }
    }
    for (const w of (env['NEXUS_AI_WRITERS'] ?? '').split(':').filter((p) => isAbsolute(p) && p !== '/')) {
        if (fold(w) !== fold(real) && under(real, w)) {
            return { why: `is inside ${w}, a directory an AI writes, which could put a link in its place` };
        }
    }
    return { real };
}

/** The descriptor Claude reads the token from. */
export const kTokenDescriptor = 3;

/** The variables Claude's shell commands must never see, whatever put them in its environment. */
export const kLoginVariables = [
    'CLAUDE_CODE_OAUTH_TOKEN', 'CLAUDE_CODE_OAUTH_TOKEN_FILE_DESCRIPTOR', 'CLAUDE_CODE_OAUTH_REFRESH_TOKEN',
    'CLAUDE_CODE_SESSION_ACCESS_TOKEN', 'ANTHROPIC_API_KEY', 'ANTHROPIC_AUTH_TOKEN',
] as const;

/** A path as given and as the file system resolves it (macOS has /var -> /private/var): both, when they differ. */
export function bothForms(path: string, realpath: (p: string) => string = realpathSync): string[] {
    const given = path.replace(/\/+$/, '');
    let real = given;
    try {
        real = realpath(given);
    } catch {
        // Not there yet: the given path is the one to deny, and it will be the one made.
    }
    return real === given ? [given] : [given, real];
}

/**
 * A grant root as its check found it (grant-root.ts): its name and `real`, the real path that check resolved it to,
 * both when they differ (macOS: /var is /private/var, or the case on disk). Worked out from the two, never by resolving
 * the name again: the check found them the same directory.
 */
export function checkedForms(name: string, real: string): string[] {
    const given = name.replace(/\/+$/, '') || '/';
    return given === real ? [real] : [given, real];
}

/** What the wall keeps every tool from: the logins, and the files that would run a command outside the sandbox. */
export interface Wall {
    secrets: string[];  // the accounts' directory, both forms: never read, never written
    config: string[];   // the settings and MCP files Claude loads at its start: never written by a tool
}

/**
 * Files Claude's sandbox keeps every command from writing by itself, wherever they are. They stay out of the sandbox's
 * denyWrite: the sandbox needs no second rule for them, and on Linux a denied path that does not exist yet is held
 * open inside the sandbox in a way a shell reading it fails on. The file tools' deny rules and the hook still name them.
 */
export const kClaudeSandboxProtects = new Set(['.gitconfig', '.profile', '.bash_profile', '.bash_login', '.bashrc',
    '.bash_logout', '.zshrc', '.zshenv', '.zprofile', '.zlogin', '.zlogout', '.npmrc', '.envrc']);

/**
 * Under `home`, the files the person's own programs run or read commands from on their own, outside the sandbox: the
 * shells' startup files, login and session agents, and the config of git, ssh, tmux,
 * editors and the tools whose config names a program to run (a credential helper, an alias, an exec plugin). The
 * person edits them. The first line is protected in the sandbox by Claude's sandbox itself
 * (kClaudeSandboxProtects), and only from the file tools here.
 */
export const kRunsLaterUnderHome = [
    '.gitconfig', '.profile', '.bash_profile', '.bash_login', '.bashrc', '.bash_logout', '.zshrc', '.zshenv',
    '.zprofile', '.zlogin', '.zlogout', '.npmrc', '.envrc',
    '.config/git', '.ssh', 'Library/LaunchAgents', '.config/fish', '.config/environment.d', '.pam_environment',
    '.config/systemd', '.config/autostart', '.local/share/systemd',
    '.tmux.conf', '.config/tmux', '.vimrc', '.vim', '.config/nvim', '.emacs', '.emacs.d',
    '.claude', '.claude.json', '.config/gh', '.docker', '.kube', '.aws', '.config/go', '.cargo/config.toml',
    '.cargo/config', '.config/direnv', '.direnvrc',
    // nova-bus's own settings: its mark that the caller is nexus-server (`nexus-server` there), which an AI must not make.
    '.config/nova-bus',
] as const;

/** The names nexus-server keeps in its directory, ~/.nexus/server (src/server/home.h), whether they exist yet or not. */
const kServerNames = [
    'config', 'drivers', 'nexus-config', 'store', 'server.sock', 'server.log', 'signin.sock', 'signin-bin', 'accounts', 'harness', 'vault', 'vault-jobs', 'tool-grants', 'fleet-config',
    'services.json', 'policy.bundle.json', 'policy-runtime', 'nova-registry.json', 'catalogs', 'ai-info', 'ais',
];

/**
 * Everything under ~/.nexus but the session's own Claude state `configDir`: at each level from ~/.nexus down to the
 * state directory, every other entry, those on disk and those nexus-server makes (`list` reads a directory; one that
 * is not there lists nothing). The server's drivers file, config and store, and the other accounts' state, are what
 * nexus-server and the other sessions read or run.
 */
export function nexusOutsideState(home: string, configDir: string, list: (dir: string) => string[]): string[] {
    return outsideOf(`${home}/.nexus`, configDir, list, nexusNames(home));
}

/** The names nexus has in its own directories under `home` whether they exist yet or not: kServerNames, and `server`. */
function nexusNames(home: string): (dir: string) => readonly string[] {
    return (dir) => dir === `${home}/.nexus/server` ? kServerNames : dir === `${home}/.nexus` ? ['server'] : [];
}

/**
 * Everything in `top` but the way down to `own`: at each level from `top` down to `own`, every other entry, those on
 * disk (`list`) and those `names` gives for that level. `top` whole when `own` is not in it.
 */
export function outsideOf(top: string, own: string, list: (dir: string) => string[],
    names: (dir: string) => readonly string[] = () => []): string[] {
    if (!own.startsWith(`${top}/`)) {
        return [top];
    }
    const out: string[] = [];
    let dir = top;
    for (const step of own.slice(top.length + 1).split('/')) {
        for (const n of new Set([...list(dir), ...names(dir)])) {
            if (n !== step) {
                out.push(`${dir}/${n}`);
            }
        }
        dir = `${dir}/${step}`;
    }
    return out;
}

/**
 * `config` with every path that holds one of `own` (the AI's memory directory, both forms) replaced by everything in
 * it but the way down to that one (outsideOf): the AI may write that directory, and still nothing beside it or above
 * it. A path that is one of `own`, or inside one, stays (wallOptions refuses such a memory directory first).
 */
export function carveOut(config: readonly string[], own: readonly string[], home: string,
    list: (dir: string) => string[] = listDir): string[] {
    const out: string[] = [];
    for (const p of config) {
        const inner = own.find((m) => m !== p && within(m, p));
        if (inner === undefined) {
            out.push(p);
        } else {
            out.push(...carveOut(outsideOf(p, inner, list, nexusNames(home)), own, home, list));
        }
    }
    return [...new Set(out)];
}

/**
 * The files no tool may write, because what they name runs outside the sandbox later: the settings and MCP files of a
 * session in `cwd` with Claude's state in `configDir` (a helper or an MCP server there runs when Claude next starts;
 * settings hooks are off, kNoSettingsHooks); everything nexus-server and the other sessions read under ~/.nexus
 * (nexusOutsideState); the `programs` nexus runs outside the sandbox (node, the driver, the sandbox's own bwrap and
 * socat, and every directory on the PATH under `home`); and under `home` what the person's own programs run on their
 * own (kRunsLaterUnderHome). (Claude's sandbox also keeps commands off every .git/config and .git/hooks.) The person
 * edits them.
 */
export function configFiles(cwd: string, configDir: string, home: string, programs: readonly string[] = [],
    list: (dir: string) => string[] = listDir): string[] {
    return [
        `${cwd}/.claude/settings.json`, `${cwd}/.claude/settings.local.json`, `${cwd}/.mcp.json`,
        `${configDir}/settings.json`, `${configDir}/settings.local.json`, `${configDir}/.claude.json`,
        ...nexusOutsideState(home, configDir, list),
        ...programs,
        ...kRunsLaterUnderHome.map((f) => `${home}/${f}`),
    ];
}

function listDir(dir: string): string[] {
    try {
        return readdirSync(dir);
    } catch {
        return [];
    }
}

/**
 * What nexus runs outside the sandbox that lives where the AI could otherwise write: the node running the driver, the
 * driver's own directory (its code and packages), the Claude --claude names (`claude`: that path, and the folder its
 * real file is in, where an updater puts the next version beside it, as ~/.local/share/claude/versions; that folder
 * only when it is not HOME or above it), the sandbox's bwrap and socat (NEXUS_SANDBOX_BIN, tools.ts), and each
 * directory on the PATH under `home` (a program there runs in the person's shell, and in nexus-server's when it looks
 * one up).
 */
export function programsOf(home: string, execPath: string, driverDir: string,
    env: Readonly<Record<string, string | undefined>>, claude?: string,
    realpath: (p: string) => string = realpathSync): string[] {
    const under = (p: string): boolean => p === home || p.startsWith(`${home}/`);
    const out = [dirname(execPath), driverDir];
    if (claude !== undefined && isAbsolute(claude)) {
        out.push(claude);
        const real = (() => { try { return realpath(claude); } catch { return claude; } })();
        const folder = dirname(real);
        if (real !== claude) out.push(real);
        if (folder !== '/' && !within(home, folder)) out.push(folder);
    }
    const sandboxBin = env[kSandboxBinVariable];
    if (sandboxBin !== undefined && sandboxBin !== '') {
        out.push(sandboxBin);
    }
    for (const d of (env['PATH'] ?? '').split(':')) {
        if (isAbsolute(d) && under(d) && d !== home) {
            out.push(d);
        }
    }
    return [...new Set(out.map((p) => p.replace(/\/+$/, '')))];
}

/**
 * The person's credential stores under HOME that no AI but the admin reads (docs/secrets.md, "Lockdown", step 1):
 * the macOS keychains, the GitHub CLI's login, git's and curl's credential files, and nova-secrets' store, keys and
 * pins, and nova-bus's settings (its mark that the caller is nexus-server). GitHub and the fleet's secrets reach an AI only through the server's tools. ~/.ssh joins them once ssh and git
 * go through the server's tools too.
 */
export const kCredentialStores = ['Library/Keychains', '.config/gh', '.git-credentials', '.netrc', '_netrc',
    '.config/git/credentials', '.config/nova-secrets', '.config/nova-bus'] as const;

/** nova-secrets' own variables naming a store, key or pins elsewhere: kept out as well, wherever they point. */
export const kSecretsVariables = ['NOVA_SECRETS_STORE', 'NOVA_SECRETS_KEY', 'NOVA_SECRETS_PINS'] as const;

/** kCredentialStores under `home`, and what kSecretsVariables name in `env` (absolute paths only). */
export function credentialStoresOf(home: string, env: Readonly<Record<string, string | undefined>>): string[] {
    const named = kSecretsVariables.map((v) => env[v]).filter((p): p is string => typeof p === 'string' && isAbsolute(p) && p !== '/');
    return [...new Set([...kCredentialStores.map((p) => `${home}/${p}`), ...named.map((p) => p.replace(/\/+$/, ''))])];
}

/** The wall for a session: the accounts' directory under `home`, the person's credential stores
 * (credentialStoresOf), and the config files of `cwd` and `configDir`. */
export function wallOf(home: string, cwd: string, configDir: string, realpath: (p: string) => string = realpathSync,
    programs: readonly string[] = [], env: Readonly<Record<string, string | undefined>> = {},
    exists: (p: string) => boolean = existsSync): Wall {
    const resolveDir = (f: string): string[] => {
        const i = f.lastIndexOf('/');
        return bothForms(f.slice(0, i), realpath).map((d) => `${d}${f.slice(i)}`);
    };
    return {
        secrets: [accountsDir(home), ...['vault', 'vault-jobs', 'tool-grants', 'fleet-config'].map(name => dirname(accountsDir(home)) + '/' + name),
            // Only those there: a store that does not exist holds nothing, and on Linux a denied path that is not
            // there is made inside the sandbox (wallSandbox, kClaudeSandboxProtects).
            ...credentialStoresOf(home, env).filter((p) => exists(p))]
            .flatMap(path => bothForms(path, realpath)),
        config: [...new Set(configFiles(cwd, configDir, home, programs).flatMap(resolveDir))],
    };
}

/**
 * The sandbox every shell command runs in: on, with no way to run a command outside it, the accounts' directory
 * neither readable nor writable, the config files not writable, and the login variables unset. Writing stays open
 * wherever it was (`writable`: the person's home, the working directory and the temporary directories), but for the
 * config files (`wall.config`: the settings Claude loads, nexus's own files and programs, and what the person's own
 * unsandboxed programs would run later). A command's only way out to the network is a proxy, and the proxy is the
 * driver's (`egressPort`, egress.ts): it refuses this machine's own addresses, so ssh and git reach the fleet while a
 * local daemon (sshd above all, which would log the AI in as the person, outside the sandbox) is not reached directly by
 * the spellings of this machine the test tries; by way of another machine it is (docs/secrets.md, what stays open).
 * The local sockets tried are not reachable either. Claude's own sandbox also never lets a command write
 * .git/config or .git/hooks (what the person's git would run): git init, clone and config fail in it.
 */
export function wallSandbox(wall: Wall, writable: readonly string[], egressPort: number, limit?: Limit) {
    return {
        enabled: true,
        failIfUnavailable: true,
        autoAllowBashIfSandboxed: true,
        allowUnsandboxedCommands: false,
        network: { httpProxyPort: egressPort, socksProxyPort: egressPort },
        filesystem: {
            // A limited AI (limitOf): it writes only its directory and the temporary ones, and reads none of the
            // data roots and HOME but what allowRead names (allowRead takes precedence over denyRead, never over the
            // secrets, which no allowed folder holds).
            allowWrite: limit === undefined ? [...writable] : [...limit.allowWrite],
            ...(limit === undefined ? {} : { allowRead: [...limit.allowRead] }),
            denyRead: [...wall.secrets, ...(limit === undefined ? [] : limit.denyRead)],
            denyWrite: [...wall.secrets,
                ...wall.config.filter((p) => !kClaudeSandboxProtects.has(p.slice(p.lastIndexOf('/') + 1)))],
        },
        credentials: {
            files: wall.secrets.map((path) => ({ path, mode: 'deny' as const })),
            envVars: kLoginVariables.map((name) => ({ name, mode: 'deny' as const })),
        },
    } satisfies SandboxSettings;
}

/**
 * What the person's git runs, by name, anywhere: a repository's config and hooks, and `commondir`, which makes a
 * directory a git directory under another name. Deny rules: the file tools may not create or change them, and Claude
 * also denies them to every shell command on macOS (it merges Edit deny rules into the sandbox's denyWrite), which
 * costs the AI's shell only `git worktree add` (it writes commondir). Best effort (docs/secrets.md, "The token wall").
 * A `.git` file or directory and a `HEAD` are refused to the file tools by the hook instead (kGitNames, toolRefusal):
 * as deny rules they reach the macOS sandbox too, and there they stop every commit (measured, 2026-11-15: git writes
 * .git/index.lock and .git/logs/HEAD).
 */
export const kGitNameRules = [
    'Edit(//**/.git/config)', 'Edit(//**/.git/hooks)', 'Edit(//**/.git/hooks/**)', 'Edit(//**/commondir)',
] as const;

/**
 * A name as a case-insensitive volume compares it, or more strictly: compatibility forms folded to their plain letter
 * (NFKC: the long s U+017F is s, the Kelvin sign is K), then case folded (upper then lower, so a final sigma and a
 * sigma meet). Deny-leaning: some names this folds together (a fullwidth letter and its plain one) are two names on
 * the volume, and the hook refuses both.
 */
export function folded(name: string): string {
    return name.normalize('NFKC').toUpperCase().toLowerCase().normalize('NFKC');
}

/** The names the hook keeps the file tools from writing, folded: a `.git` anywhere in the path, or a git directory's files. */
const kGitNames = new Set(['head', 'commondir']);

/**
 * Whether `abs` is what makes a git directory, by name: in or at a `.git`, or a git directory's HEAD or commondir.
 * Names compared folded, on every volume (deny-leaning: on a case-sensitive one a file named `head` is refused too).
 */
export function isGitName(abs: string): boolean {
    const parts = abs.split('/').map(folded);
    return parts.includes('.git') || kGitNames.has(parts[parts.length - 1] ?? '');
}

/**
 * The permission rules that keep Claude's file tools out of the accounts' directory, and from writing the config
 * files (`//` starts an absolute path; Edit rules cover Write and NotebookEdit too). Deny rules hold in
 * bypassPermissions mode.
 */
export function wallDenyRules(wall: Wall, limit?: Pick<Limit, 'ssh'>): string[] {
    const rules: string[] = [...kGitNameRules];
    // A limited AI's file tools are kept off ~/.ssh by rule too, beside Claude's working-directory limit.
    for (const p of [...wall.secrets, ...(limit === undefined ? [] : limit.ssh)]) {
        for (const tool of ['Read', 'Edit']) {
            rules.push(`${tool}(/${p})`, `${tool}(/${p}/**)`);
        }
    }
    for (const f of wall.config) {
        rules.push(`Edit(/${f})`, `Edit(/${f}/**)`);
    }
    return rules;
}

/**
 * What git that Claude runs outside the sandbox (its own git status and log at the start of a session) and every git
 * command an AI runs takes, over anything a repository's own files say: no file-system monitor command, and no look
 * inside a submodule's working tree (whose git directory a command could have planted, with a config that names a
 * program to run). A submodule whose checked-out commit moved still shows; changes inside its working tree do not.
 */
export const kGitHardening = [['core.fsmonitor', 'false'], ['diff.ignoreSubmodules', 'dirty']] as const;

/** `env` with kGitHardening added after the git settings it already gives (GIT_CONFIG_COUNT and its pairs). */
export function hardenedGitEnv(env: Readonly<Record<string, string>>): Record<string, string> {
    const first = Number(env['GIT_CONFIG_COUNT'] ?? 0);
    if (!Number.isSafeInteger(first) || first < 0) {
        throw new Error('Invalid Git config count');
    }
    const out: Record<string, string> = { ...env, GIT_CONFIG_COUNT: String(first + kGitHardening.length) };
    kGitHardening.forEach(([key, value], i) => {
        out[`GIT_CONFIG_KEY_${String(first + i)}`] = key;
        out[`GIT_CONFIG_VALUE_${String(first + i)}`] = value;
    });
    return out;
}

/** Settings hooks run outside the sandbox: off, flag settings (the SDK's own hooks, the wall's among them, still run). */
export const kNoSettingsHooks = { disableAllHooks: true } as const;

/** What the hook needs to look at the file system: a seam for the unit tests. */
export interface WallFs {
    realpath(p: string): string;
    /** The device and inode of `p`, following links, or undefined when there is none. */
    identity(p: string): string | undefined;
    /** The files in the accounts' directory, recursively, as paths. */
    files(root: string): string[];
}

export const realFs: WallFs = {
    realpath: (p) => realpathSync(p),
    identity(p) {
        try {
            const st = statSync(p);
            return `${st.dev}:${st.ino}`;
        } catch {
            return undefined;
        }
    },
    files(root) {
        const out: string[] = [];
        const walk = (dir: string, depth: number): void => {
            if (depth > 4) {
                return;
            }
            let names: string[];
            try {
                names = readdirSync(dir);
            } catch {
                return;
            }
            for (const name of names) {
                const p = `${dir}/${name}`;
                try {
                    const st = lstatSync(p);
                    if (st.isDirectory()) {
                        walk(p, depth + 1);
                    } else if (st.isFile()) {
                        out.push(p);
                    }
                } catch {
                    // Gone since the listing: nothing to guard.
                }
            }
        };
        walk(root, 0);
        return out;
    },
};

/** The path fields of a tool's input, by name: one path, or a list of them (`paths`, `file_paths`). */
const kPathField = /^(file_|notebook_)?paths?$/;
/** The fields that are commands, patterns or addresses: what a call acts on, never what it writes. */
const kTargetField = /^(commands?|urls?|patterns?|globs?|(file_|notebook_)?paths?)$/;

/**
 * Each string a field named by `field` holds, at any depth of the input (a tool may nest its arguments, or take a
 * list): a string, or each string in a list. Text in any other field (a document being written) is not looked at.
 */
function fieldsOf(input: unknown, field: RegExp, depth = 0): string[] {
    const out: string[] = [];
    if (depth > 8 || typeof input !== 'object' || input === null) {
        return out;
    }
    for (const [key, v] of Object.entries(input)) {
        if (field.test(key) && typeof v === 'string') {
            out.push(v);
        } else if (field.test(key) && Array.isArray(v)) {
            out.push(...v.filter((x): x is string => typeof x === 'string'));
        }
        if (typeof v === 'object' && v !== null) {
            out.push(...fieldsOf(v, field, depth + 1));
        }
    }
    return out;
}

/** The path arguments a tool call names, by the tool's input fields. */
function pathsOf(input: Record<string, unknown>): string[] {
    return fieldsOf(input, kPathField).filter((p) => p !== '');
}

/** The input fields that are commands, patterns or addresses: what a call acts on, never what it writes. */
function targetsOf(input: Record<string, unknown>): string[] {
    return fieldsOf(input, kTargetField);
}

/** Whether `p` is `root` or inside it. */
function within(p: string, root: string): boolean {
    return p === root || p.startsWith(`${root}/`);
}

/** `p` joined to the directory `dir` as it is written, nothing normalised (the file system resolves `..` after a link). */
function joined(dir: string, p: string): string {
    return isAbsolute(p) ? p : `${dir}/${p}`;
}

/**
 * Where `p` is on disk: its realpath, or for a path that does not exist yet (a file to write), the realpath of its
 * nearest folder that does, with the rest of the path after it. A link to a protected folder with a new file name
 * resolves into the folder. `p` as given when no part of it resolves.
 */
export function realOf(p: string, fs: Pick<WallFs, 'realpath'>): string {
    let dir = p;
    let rest = '';
    for (;;) {
        try {
            const r = fs.realpath(dir);
            return rest === '' ? r : resolve(r, rest);
        } catch {
            // Not there: one folder up.
        }
        const parent = dirname(dir);
        if (parent === dir) {
            return p;
        }
        const name = dir.slice(parent.length).replace(/^\/+/, '');
        rest = rest === '' ? name : `${name}/${rest}`;
        dir = parent;
    }
}

/**
 * Whether the real path `real` is one of `roots` or inside one, by folder identity (device and inode): on a
 * case-insensitive volume one folder has many spellings. A root is also matched by each folder above it that exists
 * and the rest of its path, the rest compared folded, so a root not made yet and every folded spelling of a root are
 * caught (deny-leaning: on a case-sensitive volume, and for a fullwidth letter, those are other names).
 */
function insideByIdentity(real: string, roots: readonly string[], fs: Pick<WallFs, 'identity'>): boolean {
    const index: { id: string; tail: string }[] = [];
    for (const root of roots) {
        let q = root;
        let tail = '';
        for (;;) {
            const id = fs.identity(q);
            if (id !== undefined) {
                index.push({ id, tail: folded(tail) });
            }
            const parent = dirname(q);
            if (parent === q) {
                break;
            }
            const name = q.slice(parent.length).replace(/^\/+/, '');
            tail = tail === '' ? name : `${name}/${tail}`;
            q = parent;
        }
    }
    let a = real;
    let rest = '';
    for (;;) {
        const id = fs.identity(a);
        if (id !== undefined) {
            const r = folded(rest);
            if (index.some((e) => e.id === id && (e.tail === '' || r === e.tail || r.startsWith(`${e.tail}/`)))) {
                return true;
            }
        }
        const parent = dirname(a);
        if (parent === a) {
            return false;
        }
        const name = a.slice(parent.length).replace(/^\/+/, '');
        rest = rest === '' ? name : `${name}/${rest}`;
        a = parent;
    }
}

/** The literal folder a glob pattern starts in (`base` for a relative pattern), up to its first segment with a wildcard. */
function globBase(pattern: string, base: string): string {
    const out: string[] = [];
    for (const seg of joined(base, pattern).split('/')) {
        if (/[*?[{]/.test(seg)) {
            break;
        }
        out.push(seg);
    }
    return out.join('/') || '/';
}

/** The paths a call opens or searches: its path fields, and the folder each Glob or Grep file pattern starts in. */
function openedOf(tool: string, input: Record<string, unknown>, cwd: string): string[] {
    const out = pathsOf(input);
    const base = typeof input['path'] === 'string' && input['path'] !== '' ? input['path'] : cwd;
    // A search with no path searches the working directory: judged as one that names it.
    if (/^(Glob|Grep)$/.test(tool) && base === cwd) {
        out.push(cwd);
    }
    if (/^Glob$/.test(tool) && typeof input['pattern'] === 'string') {
        out.push(globBase(input['pattern'], base));
    }
    if (typeof input['glob'] === 'string') {
        out.push(globBase(input['glob'], base));
    }
    return out;
}

/** Every form of the path argument `raw` the wall judges: as written, normalised, and where each is on disk. */
function formsOf(raw: string, cwd: string, home: string, fs: WallFs): { forms: string[]; reals: string[] } {
    const given = raw === '~' ? home : raw.startsWith('~/') ? `${home}/${raw.slice(2)}` : raw;
    const written = joined(cwd, given);
    const normal = resolve(cwd, given);
    const reals = [...new Set([realOf(written, fs), realOf(normal, fs)])];
    return { forms: [...new Set([written, normal, ...reals])], reals };
}

/** The tools that write a file at their path. */
const kWriters = /^(Write|Edit|MultiEdit|NotebookEdit)$/;

/**
 * Why the hook refuses the tool call, or undefined to let it go on. `wall` from wallOf, `cwd` the call's working
 * directory, `home` HOME (a `~` in a path is it).
 */
export function toolRefusal(tool: string, input: Record<string, unknown>, wall: Wall, cwd: string, home: string,
    fs: WallFs, limit?: Pick<Limit, 'roots' | 'reads'>): string | undefined {
    const refused = 'nexus keeps every tool out of the accounts\' directory, where the logins are; a secret is asked for '
        + 'with the in-app secret dialog, never read';
    // A command, pattern, URL or path that names the directory by an absolute spelling. (Text that only mentions it,
    // such as a document being written, is not looked at.)
    const spellings = [...wall.secrets, '~/.nexus/server/accounts', '$HOME/.nexus/server/accounts',
        '${HOME}/.nexus/server/accounts', `${home}/.nexus/server/accounts`];
    for (const t of targetsOf(input)) {
        if (spellings.some((p) => t.includes(p))) {
            return refused;
        }
    }
    // A URL a fetch tool would follow: only http and https, never a file.
    if (/fetch/i.test(tool) && typeof input['url'] === 'string' && !/^https?:\/\//i.test(input['url'])) {
        return `${tool} takes only http and https URLs here`;
    }
    // A path a file tool would open or search: by every spelling of it (doubled slashes, `..`, `~`), by where it
    // resolves (a link, a file not made yet under a linked folder), by folder identity (another case on a
    // case-insensitive volume), and by what file it is (a hard link has another name).
    let guarded: Set<string> | undefined;
    const inside = (forms: readonly string[], reals: readonly string[], roots: readonly string[]): boolean =>
        forms.some((f) => roots.some((r) => within(f, r))) || reals.some((r) => insideByIdentity(r, roots, fs));
    for (const raw of openedOf(tool, input, cwd)) {
        const { forms, reals } = formsOf(raw, cwd, home, fs);
        if (inside(forms, reals, wall.secrets)) {
            return refused;
        }
        if (kWriters.test(tool) && inside(forms, reals, wall.config)) {
            return `nexus keeps tools from writing the settings and MCP files Claude loads (${raw}): what they run would `
                + 'run outside the sandbox; the person edits them';
        }
        if (kWriters.test(tool) && forms.some(isGitName)) {
            return `nexus keeps the file tools from writing what makes a git directory (${raw}): the person's git runs `
                + 'what its config names; use git itself in the shell';
        }
        // A limited AI: every place the path is on disk must be in its directory (or, to read, its project's
        // memory folder), by the path as resolved, links followed. Deny-leaning: another spelling of the directory
        // (another case on a case-insensitive volume) is refused here, and Claude's own limit judges it too.
        if (limit !== undefined) {
            const places = kWriters.test(tool) ? limit.roots : [...limit.roots, ...limit.reads];
            if (!reals.every((r) => places.some((p) => within(r, p)))) {
                return limitedRefusal(raw, kWriters.test(tool), limit, cwd);
            }
        }
        const id = fs.identity(reals[0] ?? raw);
        if (id === undefined) {
            continue;
        }
        if (guarded === undefined) {
            guarded = new Set<string>();
            for (const p of wall.secrets) {
                for (const f of fs.files(p)) {
                    const fid = fs.identity(f);
                    if (fid !== undefined) {
                        guarded.add(fid);
                    }
                }
            }
        }
        if (guarded.has(id)) {
            return refused;
        }
    }
    return undefined;
}

/**
 * The end of every capability refusal nexus gives an AI: who grants it, how, and how to ask (`how` the change that
 * grants it, `what` what the AI names when it asks). The words are defined once, in tests/policy/refusal_cases.json
 * (site way-out), and said the same by tools/capabilities (WayOut), src/accounts/way_out.h and credentials.star.
 */
export function wayOut(how: string, what: string): string {
    return `the person, or the AI marked admin in ais.json, grants it by ${how}; ask for it with nexus_bus_send to the `
        + `admin AI, or ask the person in your tab, naming ${what} and what you need it for`;
}

/**
 * A limited AI's file tool refused a path outside its directory: never a dead end (cold reader's audit, 2026-12-05),
 * it says where the tool does reach (`write`: the places it writes, else the places it reads), that the shell also
 * writes the AI's own temporary directory, and who grants another directory and how to ask.
 */
export function limitedRefusal(raw: string, write: boolean, limit: Pick<Limit, 'roots' | 'reads'>, cwd: string): string {
    const places = [...new Set(write ? limit.roots : [...limit.roots, ...limit.reads])];
    return `nexus limits this AI to its directory, ${limit.roots[0] ?? cwd}: ${raw} is outside it (docs/accounts.md, `
        + `"limit"). Its file tools ${write ? 'write' : 'read'} ${places.join(', ') || cwd} only; its shell also writes `
        + 'its own temporary directory, $TMPDIR (never /tmp). For another directory, '
        + wayOut('adding it to this AI\'s startup.writable_dirs (to write) or startup.readable_dirs (to read only) in '
            + 'nova-config, which its next start takes', 'the directory');
}

/** This machine's process table, for the kill rule (nexus-kill.ts): read only for a command that kills. */
export const processTable = (): ProcRow[] =>
    psTable(([program = '/bin/ps', ...rest]) => execFileSync(program, rest, { encoding: 'utf8', maxBuffer: 64 << 20, timeout: 5000 }));

/**
 * The root rule's hook alone (roots.ts), for an AI that runs with no sandbox (ais.json's admin mark, --no-sandbox): it
 * has no wall, and the rule still refuses a command that acts on a root before it runs. `aiDir` is the AI's directory.
 * Its shell reads ~/.ssh, so the SSH identity rule is here too (ssh-identity.ts): `sshAllow` is the allow list of keys
 * under ~/.ssh, read only for a command that names ssh, scp, sftp, rsync or git. A walled AI's shell cannot read
 * ~/.ssh at all (wall-floor.ts).
 */
export function rootHooks(aiDir: string, home: string, realpath: (p: string) => string = realpathSync,
    table: () => readonly ProcRow[] = processTable, sshAllow: () => readonly string[] = () => sshAllowList(home)):
    Partial<Record<HookEvent, HookCallbackMatcher[]>> {
    return {
        PreToolUse: [{
            hooks: [async (input) => {
                if (input.hook_event_name !== 'PreToolUse') {
                    return Promise.resolve({});
                }
                const toolInput = typeof input.tool_input === 'object' && input.tool_input !== null
                    ? input.tool_input as Record<string, unknown> : {};
                let why: string | undefined;
                try {
                    const at = input.cwd === '' ? aiDir : input.cwd;
                    why = laterWorkRefusal(input.tool_name, toolInput)
                        ?? rootToolRefusal(input.tool_name, toolInput, at, aiDir, home, realpath)
                        ?? nexusKillToolRefusal(input.tool_name, toolInput, table, process.ppid, process.pid)
                        ?? sshIdentityToolRefusal(input.tool_name, toolInput, at, home, sshAllow, realpath);
                } catch (e) {
                    why = `nexus could not check this call (${e instanceof Error ? e.message : String(e)}), so it is refused`;
                }
                if (why === undefined) {
                    return Promise.resolve({});
                }
                return Promise.resolve({
                    hookSpecificOutput: { hookEventName: 'PreToolUse' as const, permissionDecision: 'deny' as const,
                        permissionDecisionReason: why },
                });
            }],
        }],
    };
}

/** The PreToolUse hook: every tool, every call, refused with the reason when the root rule or toolRefusal says so. */
export function wallHooks(wall: Wall, cwd: string, home: string, fs: WallFs = realFs,
    limit?: Pick<Limit, 'roots' | 'reads'>, resolveHost?: Resolve): Partial<Record<HookEvent, HookCallbackMatcher[]>> {
    return {
        PreToolUse: [{
            hooks: [async (input) => {
                if (input.hook_event_name !== 'PreToolUse') {
                    return Promise.resolve({});
                }
                const toolInput = typeof input.tool_input === 'object' && input.tool_input !== null
                    ? input.tool_input as Record<string, unknown> : {};
                let why: string | undefined;
                try {
                    const at = input.cwd === '' ? cwd : input.cwd;
                    why = laterWorkRefusal(input.tool_name, toolInput)
                        ?? rootToolRefusal(input.tool_name, toolInput, at, cwd, home, (p) => fs.realpath(p))
                        ?? nexusKillToolRefusal(input.tool_name, toolInput, processTable, process.ppid, process.pid)
                        ?? toolRefusal(input.tool_name, toolInput, wall, at, home, fs, limit);
                } catch (e) {
                    // A call the hook cannot judge is refused, never let through.
                    why = `nexus could not check this call (${e instanceof Error ? e.message : String(e)}), so it is refused`;
                }
                // A fetch tool runs in Claude's own process, outside the sandbox and its proxy: the host it would reach
                // is judged as the proxy judges a command's (egress.ts decide), so it never reaches this machine or a
                // cloud machine's metadata service.
                const url = toolInput['url'];
                if (why === undefined && /fetch/i.test(input.tool_name) && typeof url === 'string') {
                    let host: string | undefined;
                    try {
                        host = new URL(url).hostname;
                    } catch {
                        why = `${input.tool_name} could not read the URL ${url}`;
                    }
                    if (host !== undefined) {
                        const d = await decide(host, resolveHost);
                        if ('refused' in d) {
                            why = `${input.tool_name}: ${d.refused}`;
                        }
                    }
                }
                if (why === undefined) {
                    return {};
                }
                return {
                    hookSpecificOutput: { hookEventName: 'PreToolUse' as const, permissionDecision: 'deny' as const,
                        permissionDecisionReason: why },
                };
            }],
        }],
    };
}

/**
 * A limit widened to the process wall's directories (processWallDirs): each written directory read, written and a root
 * of the file tools, each read one read, but none that holds or is inside one of `protectedPaths` (the secrets, the
 * files of what runs outside the sandbox, the keep-outs). So the work root is never writable to an AI working inside
 * it (its own settings files are in it); its own directory and the other AIs' are, as their own entries.
 */
export function widenToWall(limit: Limit, wide: { read: readonly string[]; write: readonly string[] },
    protectedPaths: readonly string[]): void {
    const clear = (dir: string): boolean => !protectedPaths.some(p => within(dir, p) || within(p, dir));
    for (const dir of wide.write.filter(clear)) {
        limit.allowRead.push(dir);
        limit.allowWrite.push(dir);
        limit.roots.push(dir);
    }
    for (const dir of wide.read.filter(clear)) {
        limit.allowRead.push(dir);
        limit.reads.push(dir);
    }
}

/**
 * The push guard's directory the launcher gave this driver (nexus_policy push_guard: core.hooksPath, the last one named
 * among the GIT_CONFIG pairs, in `<guard>/git-hooks`): `<guard>`, or undefined. The RPC drivers' pushGuard
 * (git_grant.push_guard) answers the same for the same environment.
 */
export function pushGuardOf(env: Readonly<Record<string, string | undefined>>): string | undefined {
    const count = Number(env['GIT_CONFIG_COUNT'] ?? 0);
    let hooks: string | undefined;
    for (let i = 0; Number.isSafeInteger(count) && i < count; i++) {
        const value = env[`GIT_CONFIG_VALUE_${String(i)}`];
        if (env[`GIT_CONFIG_KEY_${String(i)}`] === 'core.hooksPath' && value !== undefined && isAbsolute(value)) hooks = value;
    }
    return hooks === undefined ? undefined : dirname(hooks);
}

/** The options of query() that build the wall (the rest are the driver's own: main.ts). */
export type WallOptions = Required<Pick<Options, 'spawnClaudeCodeProcess' | 'sandbox' | 'settings' | 'hooks'>>;

/** The driver's own directory (its package: dist/, node_modules/ and the Claude executable in it). */
export const kDriverDir = resolve(dirname(fileURLToPath(import.meta.url)), '../..');

/** Whether a path holds a character Claude's sandbox reads as a pattern (* ? [ ]) or a control character. */
export function hasWildcard(path: string): boolean {
    return Array.from(path).some(c => c.charCodeAt(0) < 32 || '*?[]'.includes(c));
}

/**
 * The wall for `account`, for a session working in `cwd`, with HOME `home`, its commands' network through the driver's
 * proxy on `egressPort` (egress.ts), and `env` the driver's (its PATH and NEXUS_SANDBOX_BIN name the programs it
 * protects). `limited` limits the AI to `cwd` (limitOf): the sandbox's reads and writes, Claude's own limit on its
 * file tools to the working directory (blockReadsOutsideWorkingDirectories and blockWritesOutsideWorkingDirectories,
 * which hold in every permission mode), deny rules on ~/.ssh, and the hook. `layers` leaves a layer out, for the
 * functional test that shows the walls under it hold alone (test/functional/wall.test.ts); the driver always builds
 * all of them.
 */
export function wallOptions(account: Account, home: string, cwd: string, stderr: (data: string) => void,
    egressPort: number, env: Readonly<Record<string, string | undefined>>,
    layers: { hook: boolean; projectSettings?: boolean } = { hook: true }, limited = false, keepsOut: readonly string[] = [], writeDirs: readonly string[] = [],
    readDirs: readonly string[] = [], memoryDir?: string, claudePath?: string): WallOptions {
    // Claude's sandbox reads its paths as patterns: a wildcard character in one would grant or deny other places than it
    // names, so a home, directory or keep-out holding one refuses the start, as a configured directory does.
    const refuseWildcard = (path: string) => {
        if (hasWildcard(path)) throw new Error(`${path} holds a wildcard character (* ? [ ]) or a control character, which the sandbox would read as a pattern; use a directory without one`);
    };
    [home, cwd, ...keepsOut, ...(memoryDir === undefined ? [] : [memoryDir])].forEach(refuseWildcard);
    const programs = programsOf(home, process.execPath, kDriverDir, env, claudePath);
    const wall = wallOf(home, cwd, account.configDir, realpathSync, programs, env);
    // Protect the parent as well as its files, including when it did not exist at the startup check.
    if (layers.projectSettings) wall.config.push(...bothForms(cwd).map(dir => dir + '/.claude'));
    const writable = [home, cwd, tmpdir(), '/tmp', '/private/tmp', '/var/folders'];
    // Every directory this wall grants the AI to write is the directory itself at this start (grant-root.ts): its own
    // directory, its memory directory, its temporary directory, and each directory the server's wall names it to
    // write. One that is a link, has a link in its path, is no directory or is another user's refuses the start; it is
    // never resolved and granted as what it names. Claude writes its own sandbox profile from these directories, and
    // nexus cannot add to it a rule that keeps one at its name while the AI runs, so this check at each start is the
    // guard here (nova-sandbox's own profile has such a rule: tools/sandbox/profile.go heldNames).
    // Each is looked at once, and the real path that look found is the one granted (checkedForms): never the name
    // resolved again after it, which another process could have changed in between.
    const itself = (what: string, dir: string): string => {
        const root = grantRoot(dir);
        if ('real' in root) return root.real;
        throw new Error(`${what} ${dir} ${'why' in root ? root.why : 'is not there'}: ${kGrantRootRule}`);
    };
    // An AI that is not limited is held to the process wall the server names (processWallDirs, docs/policy.md "The
    // process wall"): the limit's reads and writes, widened to the wall's directories.
    // Its directory by its real path, as the driver resolves a limited AI's once (run.ts prepare): Claude's file tools
    // name paths that way (macOS: /tmp is /private/tmp).
    const realCwd = itself('The AI\'s directory', cwd);
    refuseWildcard(realCwd);
    const realMemory = memoryDir === undefined ? undefined : itself('The AI\'s memory directory', memoryDir);
    // Its temporary directory is the one the server made for it and named as its TMPDIR, and no other: with none
    // named it is not started, never left to the login's own (os.tmpdir()), which every AI and the person write.
    const ownTmp = env['TMPDIR'] ?? '';
    if (ownTmp === '') {
        throw new Error('The AI was given no temporary directory of its own (TMPDIR), and it is not left to the login\'s: '
            + 'nexus-server makes one for each AI that is not the admin, and starts none without it');
    }
    const realTmp = itself('The AI\'s temporary directory', ownTmp);
    refuseWildcard(realTmp);
    // Claude's own short one beside it (env.ts claudeTmpOf, made private by makeClaudeTmp): the same, where it is there.
    const claudeTmpName = claudeTmpOf(ownTmp);
    const claudeTmp = grantRoot(claudeTmpName);
    if ('why' in claudeTmp) {
        throw new Error(`Claude's temporary directory ${claudeTmpName} ${claudeTmp.why}: ${kGrantRootRule}`);
    }
    const tmps = [...new Set([...checkedForms(ownTmp, realTmp),
        ...('real' in claudeTmp ? checkedForms(claudeTmpName, claudeTmp.real) : [claudeTmpName])])];
    // Each directory the server's wall names it to write, looked at before anything is granted from that list
    // (processWallDirs takes them as found here).
    const wallWrites = new Map<string, string>();
    if (!limited) {
        for (const dir of (env['NEXUS_WALL_WRITE'] ?? '').split(':').filter((p) => isAbsolute(p))) {
            const root = grantRoot(dir);
            if ('why' in root) throw new Error(`The wall's directory ${dir} ${root.why}: ${kGrantRootRule}`);
            if ('real' in root) wallWrites.set(dir.replace(/\/+$/, '') || '/', root.real);
        }
    }
    // With no wall named (no NEXUS_WALL_READ), still the allow-list: its own directory and the temporary ones.
    const wide = limited ? undefined
        : processWallDirs(env, home, realCwd, realpathSync, undefined, wallWrites) ?? {read: [], write: []};
    const here = realCwd;
    const limit = limited || wide ? limitOf(home, here, account.configDir, programs, process.platform, env, process.execPath,
        realpathSync, existsSync, keepsOut, tmps) : undefined;
    // An AI the server walls (limited, or held to the process wall) writes nothing in ~/.nexus with any tool, whatever
    // its directory (one working in HOME too): what is there, nexus-server and the helpers it runs read and obey, and
    // the names there are not all known now. Its shell writes none of it already, and its file tools write only its
    // directories, which are never in ~/.nexus.
    if (limit) {
        wall.config.push(...bothForms(`${home}/.nexus`));
    }
    // The host's nova-reserve ledger, written by `nova-reserve run` and `status` in the shell, and nothing else of /var/tmp.
    const reserve = novaReserveDir();
    if (reserve !== undefined && !wall.secrets.some((p) => within(reserve, p) || within(p, reserve))) {
        writable.push(reserve);
        limit?.allowWrite.push(reserve);
    }
    // A .git file at the top of its directory names where git finds the repository, and git outside the sandbox
    // (Claude's own at the start of a session, the launcher's, the person's) reads that repository's config: no tool
    // writes one there. A .git directory stays as it is (git writes in it at every commit). Where there is none, only
    // on macOS: on Linux a denied path that is not there is held open in a way that fails git (kClaudeSandboxProtects).
    const dotGit = `${realCwd}/.git`;
    const dotGitKind = (() => {
        try {
            return lstatSync(dotGit).isDirectory() ? 'directory' : 'other';
        } catch {
            return 'none';
        }
    })();
    if (dotGitKind === 'other' || (dotGitKind === 'none' && process.platform === 'darwin')) {
        wall.config.push(...bothForms(dotGit));
    }
    // The AI's own memory (memory.ts), the same on every account: its file tools and shell read and write that one
    // directory, wherever it is (in ~/.nexus, nexus's own place for it), and nothing beside it or above it. Never one
    // that is or holds a login, a keep-out or a file that runs outside the sandbox.
    const memory = memoryDir === undefined || realMemory === undefined ? [] : checkedForms(memoryDir, realMemory);
    writable.push(...memory);
    if (memory.some((m) => [...wall.secrets, ...keepsOut].some((p) => within(m, p) || within(p, m)) ||
            wall.config.some((p) => within(p, m)))) {
        throw new Error(`The AI's memory directory ${memoryDir ?? ''} is, holds or is inside a login, a keep-out or a file `
            + 'that runs outside the sandbox; give the AI another "memory" in ais.json (docs/accounts.md)');
    }
    if (memory.length > 0) {
        const carved = carveOut(wall.config, memory, home);
        wall.config.splice(0, wall.config.length, ...carved);
    }
    if (limit && wide) {
        widenToWall(limit, wide, [...wall.secrets, ...wall.config, ...keepsOut]);
        // An AI not limited reads its own Claude state whole, as it did before reads were an allow-list (its shell
        // snapshot, CLAUDE_CONFIG_DIR); a limited AI reads only the parts its shell uses (limitOf).
        limit.allowRead.push(...bothForms(account.configDir));
    }
    // A configured directory is granted only as its own real path: the server checked its name, and a link put in its
    // place since (by whoever writes its parent) would make the wall grant the link's target (~/.ssh, the person's
    // own files, another AI's directory). Refused, never resolved to what it names.
    // Each granted as that check found it, never resolved again.
    const configured = (dir: string): string => {
        const found = configuredDir(dir, home, env);
        if ('why' in found) throw new Error(`Configured directory ${dir} ${found.why}`);
        return found.real;
    };
    const directories = [...new Set(writeDirs.map(configured))];
    // An AI not limited keeps its file tools' reach into its own Claude state (its memory under projects/), as before
    // reads were an allow-list: a working directory for Claude's permissions only, not the sandbox's writes; the deny
    // rules and the hook still keep its settings files (wall.config).
    const wideWrites = limit && wide ? [...limit.roots.filter((r) => r !== here), ...bothForms(account.configDir)] : [];
    if (limit) {
        for (const m of memory) {
            limit.allowRead.push(m);
            limit.allowWrite.push(m);
            limit.roots.push(m);
        }
    }
    // The push guard's hooks and what they run are read in the wall, as the RPC drivers' walls read them: a hook the
    // shell cannot read is a push that fails, never one that is checked (docs/security.md, "The push guard").
    const guard = limit ? pushGuardOf(env) : undefined;
    if (limit && guard !== undefined) {
        for (const g of bothForms(guard)) {
            limit.allowRead.push(g);
            limit.reads.push(g);
        }
    }
    // Claude's own limit on its file tools takes the memory as one of its working directories.
    const memoryRoots = limit && realMemory !== undefined ? [realMemory] : [];
    for (const dir of new Set([...directories, ...readDirs.map(configured)])) {
        const protectedPaths = [...wall.secrets, ...wall.config, ...keepsOut];
        if (!limit || !statSync(dir).isDirectory() || limitRefusal(dir, home) ||
            protectedPaths.some(p => within(dir, p) || within(p, dir)) || Array.from(dir).some(c => '*?[]'.includes(c))) {
            throw new Error('Configured write directory overlaps a protected path or is not a directory');
        }
        limit.allowRead.push(dir);
        if (directories.includes(dir)) {
            limit.roots.push(dir);
            limit.allowWrite.push(dir);
        } else limit.reads.push(dir);
    }
    const permissions = limit === undefined ? {} : {
        blockReadsOutsideWorkingDirectories: true,
        blockWritesOutsideWorkingDirectories: true,
        blockReadsExemptPaths: [...limit.reads],
    };
    return {
        spawnClaudeCodeProcess: spawnWithToken(account.token, stderr),
        ...(directories.length || wideWrites.length || memoryRoots.length
            ? {additionalDirectories: [...new Set([...directories, ...wideWrites, ...memoryRoots])]} : {}),
        sandbox: wallSandbox(wall, writable, egressPort, limit),
        settings: { permissions: { deny: wallDenyRules(wall, limit), ...permissions }, ...kNoSettingsHooks },
        hooks: layers.hook ? wallHooks(wall, here, home, realFs, limit) : {},
    };
}

/**
 * Starts Claude's process with the token on descriptor 3, a socket: written with its newline and closed, so Claude
 * reads it once and the descriptor is gone before any tool runs. The token is in no environment and no argument.
 * Claude's standard error goes to `stderr`.
 */
export function spawnWithToken(token: string, stderr: (data: string) => void): (options: SpawnOptions) => SpawnedProcess {
    return (options) => {
        const env: Record<string, string> = {};
        for (const [name, value] of Object.entries(options.env)) {
            if (value !== undefined && !(kLoginVariables as readonly string[]).includes(name)) {
                env[name] = value;
            }
        }
        env['CLAUDE_CODE_OAUTH_TOKEN_FILE_DESCRIPTOR'] = String(kTokenDescriptor);
        const child = spawn(options.command, options.args, {
            ...(options.cwd === undefined ? {} : { cwd: options.cwd }),
            env,
            signal: options.signal,
            stdio: ['pipe', 'pipe', 'pipe', 'pipe'],
            windowsHide: true,
        });
        const tokenPipe = child.stdio[kTokenDescriptor];
        if (tokenPipe !== null && tokenPipe !== undefined && 'end' in tokenPipe) {
            tokenPipe.on('error', () => { /* Claude gone before it read: its exit says why. */ });
            tokenPipe.end(`${token}\n`);
        }
        child.stderr.setEncoding('utf8');
        child.stderr.on('data', (data: string) => { stderr(data); });
        return child;
    };
}

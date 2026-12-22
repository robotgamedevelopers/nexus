// An AI's memory: one directory that belongs to the AI, the same on every account it runs on and in every directory it
// works in (docs/accounts.md, "Where an AI's memory lives"). The server names it with --memory-dir: ais.json's
// "memory" for the AI when it gives one (a directory the AI already keeps its memory in), else nexus's own place for
// it, ~/.nexus/server/ais/<AI>/memory. The driver hands it to Claude as its auto-memory directory
// (autoMemoryDirectory, main.ts), and the wall lets the AI read and write that one directory and nothing around it
// (wall.ts wallOptions). Never a copy: every account's Claude reads and writes the one directory.

import { mkdirSync, realpathSync, statSync } from 'node:fs';
import { isAbsolute } from 'node:path';

import type { Settings } from '@anthropic-ai/claude-agent-sdk';

import { accountsDir, isAccountName } from './account.js';
import { grantRoot, grantRootFix, kGrantRootRule, realRootFs, type RootFs } from './grant-root.js';

/** Where nexus keeps each AI's own state under HOME: the server's (src/server/home.h kAIsUnderHome). */
export const kAIsUnderHome = '.nexus/server/ais';

/** nexus's own place for the AI `name`'s memory under `home`, used when ais.json names none. */
export function defaultMemoryDir(home: string, name: string): string {
    return `${home.replace(/\/+$/, '')}/${kAIsUnderHome}/${name}/memory`;
}

/** Whether `dir` is nexus's own place for an AI's memory under `home`: the one form the driver makes when missing. */
export function isDefaultMemoryDir(dir: string, home: string): boolean {
    const top = `${home.replace(/\/+$/, '')}/${kAIsUnderHome}/`;
    if (!dir.startsWith(top) || !dir.endsWith('/memory')) {
        return false;
    }
    const name = dir.slice(top.length, dir.length - '/memory'.length);
    return isAccountName(name);
}

/** Why a start is refused over its memory directory, and how to fix it. */
export interface MemoryRefusal {
    cause: string;
    fix: string;
}

function codeOf(e: unknown): string {
    const code = (e as { code?: unknown }).code;
    return typeof code === 'string' ? code : '';
}

function under(p: string, root: string): boolean {
    return p === root || root === '/' || p.startsWith(`${root}/`);
}

/**
 * Why `dir`, resolved, cannot be an AI's memory with HOME `home` (as resolved), or undefined: never the root, the home
 * directory or a directory above it, ~/.ssh or anything in it, the logins' directory or anything in it, or any of
 * ~/.nexus but nexus's own place for an AI's memory.
 */
export function memoryDirRefusal(dir: string, home: string): string | undefined {
    const h = home.replace(/\/+$/, '');
    if (dir === '/' || under(h, dir)) {
        return `${dir} is ${dir === h ? 'the home directory' : 'the root or above the home directory'}`;
    }
    if (under(dir, `${h}/.ssh`)) {
        return `${dir} is in ~/.ssh`;
    }
    if (under(dir, accountsDir(h))) {
        return `${dir} is in the logins' directory, which no AI reaches`;
    }
    if (under(dir, `${h}/.nexus`) && !isDefaultMemoryDir(dir, h)) {
        return `${dir} is in ~/.nexus, where only nexus's own place for an AI's memory (~/${kAIsUnderHome}/<AI>/memory) may be`;
    }
    return undefined;
}

/** What openMemoryDir reaches the file system through: a seam for the unit tests. */
export interface MemoryFs {
    realpath(p: string): string;
    isDirectory(p: string): boolean | undefined;    // undefined: nothing there
    mkdir(p: string): void;                          // with its parents, mode 0700
    ownedByOther(p: string): boolean;
    roots?: RootFs;                                  // how grant-root.ts looks at it; none: a made-up machine's check
}

export const realMemoryFs: MemoryFs = {
    realpath: (p) => realpathSync(p),
    isDirectory(p) {
        try {
            return statSync(p).isDirectory();
        } catch (e) {
            if (codeOf(e) === 'ENOENT') return undefined;
            throw e;
        }
    },
    mkdir(p) {
        mkdirSync(p, { recursive: true, mode: 0o700 });
    },
    ownedByOther(p) {
        const uid = process.getuid?.();
        return uid !== undefined && statSync(p).uid !== uid;
    },
    roots: realRootFs,
};

/**
 * The AI's memory directory `dir` (--memory-dir) for HOME `home`, resolved, made first when it is nexus's own place
 * for it and missing (`make`; a check makes nothing and says it would), or why the start is refused. A directory
 * ais.json names must already be there: a mistyped name is refused, never made empty in its place.
 *
 * Inside the wall (`walled`: every AI but the admin) the wall grants it to write by name at every start, so it must be
 * the directory itself (grant-root.ts): a link at its name or in its path, something that is no directory, or another
 * user's directory refuses the start, and is never resolved and granted as what it names. Claude writes its own
 * sandbox profile from the directory the driver hands it, which nexus cannot edit, so this check at each start is the
 * guard for the memory directory.
 */
export function openMemoryDir(dir: string, home: string, make = true, fs: MemoryFs = realMemoryFs, walled = true):
    { dir: string } | MemoryRefusal {
    const fix = 'correct the AI\'s "memory" in ais.json, or remove it to use nexus\'s own place for the AI\'s memory '
        + '(docs/accounts.md, "Where an AI\'s memory lives"), and run `nexus-server config reload`';
    if (!isAbsolute(dir) || home === '') {
        return { cause: `the AI's memory directory ${dir} is not an absolute path, or HOME is not set`, fix };
    }
    // The memory directory as grant-root.ts found it: `real`, the one path the wall then grants (never the name looked
    // up again, which another process could have changed since), or why it is refused; nothing when the AI is not
    // walled, or on a made-up machine's check; 'missing' when nothing is at its name.
    const itself = (): { real: string } | MemoryRefusal | 'missing' | undefined => {
        if (!walled || fs.roots === undefined) return undefined;
        let root;
        try {
            root = grantRoot(dir, fs.roots);
        } catch (e) {
            return { cause: `the AI's memory directory ${dir} cannot be reached (${codeOf(e) || 'error'})`, fix };
        }
        if ('why' in root) return { cause: `the AI's memory directory ${dir} ${root.why}: ${kGrantRootRule}`,
            fix: grantRootFix('memory') };
        return 'real' in root ? { real: root.real } : 'missing';
    };
    // Before anything is made or followed: a link at its name is refused, whatever it names and whether or not that
    // is there.
    const linked = itself();
    if (typeof linked === 'object' && 'cause' in linked) return linked;
    const realHome = (() => { try { return fs.realpath(home); } catch { return home; } })();
    const nexusOwn = isDefaultMemoryDir(dir, home);
    let kind: boolean | undefined;
    try {
        kind = fs.isDirectory(dir);
    } catch (e) {
        return { cause: `the AI's memory directory ${dir} cannot be reached (${codeOf(e) || 'error'})`, fix };
    }
    if (kind === undefined) {
        if (!nexusOwn) {
            return { cause: `the AI's memory directory ${dir} does not exist`, fix: `make it, or ${fix}` };
        }
        if (!make) {
            return { dir };      // a check: the start makes it
        }
        try {
            fs.mkdir(dir);
        } catch (e) {
            return { cause: `cannot make the AI's memory directory ${dir} (${codeOf(e) || 'error'})`,
                fix: `make it with \`mkdir -p -m 700 ${dir}\`` };
        }
    } else if (!kind) {
        return { cause: `the AI's memory directory ${dir} is not a directory`, fix };
    }
    // And as it stands now, made or found: inside the wall, the path this check found is the one granted.
    const now = itself();
    if (typeof now === 'object' && 'cause' in now) return now;
    if (now === 'missing') return { cause: `the AI's memory directory ${dir} is not there`, fix };
    let real: string;
    if (now !== undefined) {
        real = now.real;
    } else {
        try {
            real = fs.realpath(dir);
        } catch (e) {
            return { cause: `the AI's memory directory ${dir} does not resolve (${codeOf(e) || 'error'})`, fix };
        }
    }
    // Checked as given and as resolved: a link must not lead the AI's writes into a place it may not write.
    const why = memoryDirRefusal(dir, home) ?? memoryDirRefusal(real, realHome);
    if (why !== undefined) {
        return { cause: `the AI's memory directory cannot be used: ${why}`, fix };
    }
    if (fs.ownedByOther(real)) {
        return { cause: `the AI's memory directory ${real} belongs to another user`, fix };
    }
    return { dir: real };
}

/**
 * The flag settings Claude starts with, `settings` (the wall's, or none), with `dir` as its auto-memory directory:
 * flag settings come before every settings file, so only a machine's managed policy could put the memory elsewhere.
 * With memory `off` (--no-memory: ais.json's "memory": false, docs/one-home.md "No memory"), Claude's auto-memory is
 * turned off instead: it neither reads nor writes one, and no directory is made or opened in the wall.
 */
export function withMemory(settings: Settings | string | undefined, dir: string | undefined, off = false):
    Settings | string | undefined {
    if (off) {
        if (typeof settings === 'string') {
            throw new Error('the flag settings are a file, so the AI\'s memory cannot be turned off with them');
        }
        return { ...(settings ?? {}), autoMemoryEnabled: false };
    }
    if (dir === undefined) {
        return settings;
    }
    if (typeof settings === 'string') {
        // A settings file's path: the memory cannot be added to it here, and is never dropped quietly.
        throw new Error('the flag settings are a file, so the AI\'s memory directory cannot be given with them');
    }
    return { ...(settings ?? {}), autoMemoryDirectory: dir };
}
